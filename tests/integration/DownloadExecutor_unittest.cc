// 验证下载范围、读取资格、背压与取消后的文件释放。

#define BOOST_TEST_MODULE DownloadExecutorIntegration
#include <tests/integration/ContentRuntimeFixture.h>
#include <tests/integration/DownloadFixture.h>
#include <tests/support/PreviewInputFixture.h>

#include <fstream>
namespace {
Result<OpenedDownload> open(Fixture& f, const std::string& token, NodeId id, bool head = false, ContentPurpose purpose = ContentPurpose::Attachment) {
    std::optional<Result<OpenedDownload>> result;
    auto submission = f.server->transferDispatcher().submit(context(token), OpenDownloadCommand{ id, head, purpose }, [&](TaskCompletion<OpenedDownload> c) {
        result = std::move(std::get<Result<OpenedDownload>>(c.outcome));
    });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(submission));
    BOOST_REQUIRE(drive(f.loop, [&] { return result.has_value(); }));
    return std::move(*result);
}
UploadExecutor& executor(Fixture& f) { return dynamic_cast<UploadExecutor&>(f.server->transferDispatcher()); }
Result<OwnedTransferBlock> pull(Fixture& f, DownloadStream& stream, UploadOffset offset, std::size_t count, OwnedTransferBlock& block) {
    std::optional<Result<OwnedTransferBlock>> result;
    auto submission = stream.pull(offset, count, block, [&](TaskCompletion<OwnedTransferBlock> c) {
        result = std::move(std::get<Result<OwnedTransferBlock>>(c.outcome));
    });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(submission));
    BOOST_CHECK(!block);
    BOOST_REQUIRE(drive(f.loop, [&] { return result.has_value(); }));
    return std::move(*result);
}
}  // namespace

// 分段读取按写端确认推进，内容访问资格须覆盖整个读取期。
BOOST_AUTO_TEST_CASE(read_range_consumption_and_pin_lifetime) {
    Fixture f;
    f.start();
    auto token = f.login();
    auto upload = publish(f, token);
    auto opened = open(f, token, node(upload));
    BOOST_REQUIRE(opened && opened.value().stream);
    auto& stream = *opened.value().stream;
    auto cancelled = std::make_shared<unsigned>(0);
    stream.setCancellationCallback([cancelled] { ++*cancelled; });
    auto blob = opened.value().descriptor.blob.id;
    BOOST_CHECK(executor(f).blobPinned(blob));
    auto block = std::make_unique<TransferBlock>();
    auto* original = block.get();
    auto read = pull(f, stream, UploadOffset::from(1).value(), 2, block);
    BOOST_REQUIRE(read);
    block = std::move(read).value();
    BOOST_CHECK(block.get() == original);
    BOOST_CHECK_EQUAL(block->size, 2);
    BOOST_CHECK_EQUAL(block->bytes[0], 'b');
    BOOST_CHECK_EQUAL(block->bytes[1], 'c');
    auto denied = stream.pull(UploadOffset{}, 1, block, [](auto) {});
    BOOST_REQUIRE(std::holds_alternative<SubmitError>(denied));
    BOOST_CHECK(block.get() == original);
    stream.consumed(1);
    denied = stream.pull(UploadOffset{}, 1, block, [](auto) {});
    BOOST_CHECK(std::holds_alternative<SubmitError>(denied));
    stream.consumed(1);
    read = pull(f, stream, UploadOffset{}, 1, block);
    BOOST_REQUIRE(read);
    block = std::move(read).value();
    BOOST_CHECK_EQUAL(block->bytes[0], 'a');
    stream.consumed(1);
    stream.cancel();
    stream.cancel();
    BOOST_CHECK_EQUAL(*cancelled, 1);
    BOOST_CHECK(executor(f).blobPinned(blob));
    BOOST_REQUIRE(drive(f.loop, [&] { return !executor(f).blobPinned(blob); }));
}

// 仅取元数据不占正文名额，下载满载不应阻塞上传。
BOOST_AUTO_TEST_CASE(head_validates_without_slot_and_download_limit_leaves_upload_capacity) {
    Fixture f;
    f.start();
    auto token = f.login();
    auto upload = publish(f, token);
    auto a = open(f, token, node(upload)), b = open(f, token, node(upload));
    auto third = open(f, token, node(upload)), fourth = open(f, token, node(upload));
    BOOST_REQUIRE(a && b && third && fourth);
    auto denied = open(f, token, node(upload));
    BOOST_REQUIRE(!denied);
    BOOST_CHECK(denied.error().code == ErrorCode::DownloadConcurrencyLimitReached);
    auto head = open(f, token, node(upload), true);
    BOOST_REQUIRE(head);
    BOOST_CHECK(!head.value().stream);
    auto zero = std::make_unique<TransferBlock>();
    auto rejected = a.value().stream->pull(UploadOffset::from(3).value(), 1, zero, [](auto) {});
    BOOST_CHECK(std::holds_alternative<SubmitError>(rejected));
    BOOST_CHECK(zero);
    // 四条下载占满账户下载名额，上传仍有独立的方向名额。
    auto pending = f.call("POST", "/api/v1/uploads", 201,
                          { { "client_upload_id", "10000000-0000-4000-8000-000000000002" },
                            { "space_id", upload["space_id"] },
                            { "parent_id", upload["parent_id"] },
                            { "name", "second" },
                            { "length", "1" } },
                          token);
    std::optional<Result<PatchPreparation>> patch;
    auto submission = f.server->transferDispatcher().submit(
        context(token),
        PreparePatchCommand{ UploadId::parse(pending["id"].get<std::string>()).value(), UploadOffset{},
                             ByteCount::from(1).value() },
        [&](TaskCompletion<PatchPreparation> c) { patch = std::move(std::get<Result<PatchPreparation>>(c.outcome)); });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(submission));
    BOOST_REQUIRE(drive(f.loop, [&] { return patch.has_value(); }));
    BOOST_REQUIRE(*patch);
    BOOST_CHECK(std::holds_alternative<PreparedPatch>(patch->value()));
}

// 取消排队读取后仍有完成通知，随后释放对象引用。
BOOST_AUTO_TEST_CASE(cancel_queued_read_retires_pin_and_keeps_completion) {
    Fixture f;
    f.start();
    auto token = f.login();
    auto upload = publish(f, token);
    auto opened = open(f, token, node(upload));
    BOOST_REQUIRE(opened);
    auto block = std::make_unique<TransferBlock>();
    bool completed = false;
    auto submitted = opened.value().stream->pull(UploadOffset{}, 3, block, [&](TaskCompletion<OwnedTransferBlock> c) {
        BOOST_CHECK(std::holds_alternative<CancelledBeforeStart>(c.outcome));
        completed = true;
    });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(submitted));
    BOOST_CHECK(!block);
    BOOST_CHECK(std::get<AcceptedTask>(submitted).handle->cancelBeforeStart() == CancelBeforeStartResult::Cancelled);
    opened.value().stream.reset();
    BOOST_REQUIRE(drive(f.loop, [&] { return completed && !executor(f).blobPinned(opened.value().descriptor.blob.id); }));
}

// 元数据返回成功前也必须核对损坏对象与空文件。
BOOST_AUTO_TEST_CASE(corrupt_and_empty_objects_are_checked_before_metadata_success) {
    Fixture f;
    f.start();
    auto token = f.login();
    auto upload = publish(f, token);
    auto opened = open(f, token, node(upload));
    BOOST_REQUIRE(opened);
    const auto file = f.root / ".anof" / opened.value().descriptor.blob.storageKey();
    std::filesystem::resize_file(file, 1);
    auto head = open(f, token, node(upload), true);
    BOOST_REQUIRE(!head);
    BOOST_CHECK(head.error().code == ErrorCode::IntegrityError);
    auto block = std::make_unique<TransferBlock>();
    auto read = pull(f, *opened.value().stream, UploadOffset{}, 3, block);
    BOOST_REQUIRE(!read);
    BOOST_CHECK(read.error().code == ErrorCode::IntegrityError);
    // 仅清理本测试故障现场；不重启损坏实例。
}

// 空对象提供有效描述，不能发起越过末尾的读取。
BOOST_AUTO_TEST_CASE(empty_object_has_descriptor_and_never_reads_past_eof) {
    Fixture f;
    f.start();
    auto token = f.login();
    auto upload = publish(f, token, true);
    auto opened = open(f, token, node(upload));
    BOOST_REQUIRE(opened);
    BOOST_CHECK_EQUAL(opened.value().descriptor.blob.size.value(), 0);
    auto block = std::make_unique<TransferBlock>();
    auto result = opened.value().stream->pull(UploadOffset{}, 1, block, [](auto) {});
    BOOST_CHECK(std::holds_alternative<SubmitError>(result));
    BOOST_CHECK(block);
    auto directory = open(f, token, NodeId::parse(upload["parent_id"].get<std::string>()).value());
    BOOST_REQUIRE(!directory);
    BOOST_CHECK(directory.error().code == ErrorCode::NotAFile);
}

// 登出不打断已打开下载，停用账户则必须停止读取。
BOOST_AUTO_TEST_CASE(logout_does_not_revoke_open_read_but_disable_does) {
    Fixture f;
    f.start();
    auto admin = f.login();
    auto invite = f.call("POST", "/api/v1/admin/invites", 201, Json::object(), admin);
    auto user = f.call("POST", "/api/v1/auth/register", 201, registration("alice", invite["token"]));
    auto alice = f.login("alice");
    auto upload = publish(f, alice);
    auto hidden = open(f, admin, node(upload));
    BOOST_REQUIRE(!hidden);
    BOOST_CHECK(hidden.error().code == ErrorCode::NotFound);
    auto opened = open(f, alice, node(upload));
    BOOST_REQUIRE(opened);
    f.call("DELETE", "/api/v1/auth/session", 204, nullptr, alice);
    auto block = std::make_unique<TransferBlock>();
    auto read = pull(f, *opened.value().stream, UploadOffset{}, 3, block);
    BOOST_REQUIRE(read);
    block = std::move(read).value();
    opened.value().stream->consumed(3);
    const auto tag = "If-Match: \"user-" + user["id"].get<std::string>() + "-" + user["revision"].get<std::string>() + "\"\r\n";
    f.call("PATCH", "/api/v1/admin/users/" + user["id"].get<std::string>(), 200, { { "enabled", false } }, admin, tag);
    auto denied = opened.value().stream->pull(UploadOffset{}, 1, block, [](auto) {});
    BOOST_REQUIRE(std::holds_alternative<SubmitError>(denied));
    BOOST_CHECK(std::get<SubmitError>(denied) == SubmitError::Stopping);
    BOOST_REQUIRE(drive(f.loop, [&] { return !executor(f).blobPinned(opened.value().descriptor.blob.id); }));
}

// 停止须等已接纳的读取结束，并在实例解锁前释放对象。
BOOST_AUTO_TEST_CASE(stop_waits_for_accepted_pull_and_releases_pin_before_unlock) {
    Fixture f;
    f.start();
    auto token = f.login();
    auto upload = publish(f, token);
    auto opened = open(f, token, node(upload));
    BOOST_REQUIRE(opened);
    auto block = std::make_unique<TransferBlock>();
    unsigned completed = 0;
    auto submission = opened.value().stream->pull(UploadOffset{}, 3, block, [&](TaskCompletion<OwnedTransferBlock>) { ++completed; });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(submission));
    f.server->requestStop();
    f.locked();
    BOOST_REQUIRE(drive(f.loop, [&] { return f.server->state() == RuntimeState::Stopped; }));
    BOOST_CHECK_EQUAL(completed, 1);
    BOOST_CHECK(!executor(f).blobPinned(opened.value().descriptor.blob.id));
    f.locked();
    opened.value().stream.reset();
    f.server.reset();
    auto locks = system::makeLinuxInstanceLockProvider();
    BOOST_REQUIRE(locks);
    BOOST_REQUIRE(locks.value()->acquire(f.root));
}

// 上下行各占满十六个名额，关闭文件完成前不能提前归还。
BOOST_AUTO_TEST_CASE(sixteen_streams_per_direction_hold_slots_until_stop_drains_file_closes) {
    TransferPolicySettings settings;
    settings.instanceMax = TransferCount::from(16).value();
    settings.instanceDownloads = settings.downloadsPerUser = settings.defaultUploads = settings.instanceMax;
    settings.totalRates.upload = TransferRate::from(1).value();
    settings.totalRates.download = TransferRate::from(2).value();
    Fixture f(1048576, false, "127.0.0.1", 256, settings);
    f.start();
    auto token = f.login();
    auto upload = publish(f, token);
    auto id = node(upload);
    std::vector<OpenedDownload> active;
    for (int i = 0; i < 16; ++i) {
        auto result = open(f, token, id);
        BOOST_REQUIRE(result);
        active.push_back(std::move(result).value());
    }
    auto denied = open(f, token, id);
    BOOST_REQUIRE(!denied);
    // 总池和个人池同时占满时，先报告实例暂时不可用。
    BOOST_CHECK(denied.error().code == ErrorCode::Retryable);
    auto preview = open(f, token, id, false, ContentPurpose::Preview);
    BOOST_REQUIRE(!preview);
    BOOST_CHECK(preview.error().code == ErrorCode::Retryable);
    auto head = open(f, token, id, true);
    BOOST_REQUIRE(head);
    BOOST_CHECK(!head.value().stream && !head.value().allowance);
    std::vector<PreparedPatch> patches;
    for (int i = 0; i < 16; ++i) {
        auto pending = f.call("POST", "/api/v1/uploads", 201,
                              { { "client_upload_id", "10000000-0000-4000-8000-0000000000" + std::to_string(10 + i) },
                                { "space_id", upload["space_id"] },
                                { "parent_id", upload["parent_id"] },
                                { "name", "pending-" + std::to_string(i) },
                                { "length", "1" } },
                              token);
        auto key = UploadId::parse(pending["id"].get<std::string>()).value();
        std::optional<Result<PatchPreparation>> patch;
        auto submitted = f.server->transferDispatcher().submit(context(token),
                                                               PreparePatchCommand{ key, {}, ByteCount::from(1).value() },
                                                               [&](TaskCompletion<PatchPreparation> c) { patch = std::move(std::get<Result<PatchPreparation>>(c.outcome)); });
        BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(submitted));
        BOOST_REQUIRE(drive(f.loop, [&] { return patch.has_value(); }));
        BOOST_REQUIRE(*patch);
        patches.push_back(std::move(std::get<PreparedPatch>(patch->value())));
    }
    auto limited = [](auto& stream, std::size_t maximum) {
        const auto bytes = stream.allowance->acquire(65536, [] {});
        BOOST_CHECK_LE(bytes, maximum);
        if (bytes) stream.allowance->settle(bytes);
    };
    limited(patches.front(), 1024);
    limited(active.front(), 2048);
    unsigned cancellations = 0;
    for (auto& r : active) r.stream->setCancellationCallback([&] { ++cancellations; });
    f.stop();
    BOOST_CHECK_EQUAL(cancellations, 16U);
}

// 同一内容前缀以半个码点结束，正文从非零偏移横跨两个认证块。
BOOST_AUTO_TEST_CASE(preview_range_uses_same_object_without_prefix_or_extra_charge) {
    for (bool encrypted : { false, true }) {
        ContentFixture f(encrypted);
        f.start();
        auto token = f.login();
        auto bytes = std::string(kPreviewProbeBytes - 1, 'x') + "测tail";
        auto id = node(publishBytes(f, token, bytes));
        auto head = open(f, token, id, true, ContentPurpose::Preview);
        BOOST_REQUIRE(head);
        BOOST_CHECK(!head.value().stream && !head.value().allowance);
        BOOST_CHECK(std::get<PreviewType>(head.value().presentation) == PreviewType::PlainText);
        BOOST_CHECK(!executor(f).blobPinned(head.value().descriptor.blob.id));
        auto get = open(f, token, id, false, ContentPurpose::Preview);
        BOOST_REQUIRE(get && get.value().stream && get.value().allowance);
        BOOST_CHECK(get.value().descriptor.blob.sha256 == head.value().descriptor.blob.sha256);
        auto block = std::make_unique<TransferBlock>();
        auto read = pull(f, *get.value().stream, UploadOffset::from(kPreviewProbeBytes - 1).value(), 7, block);
        BOOST_REQUIRE(read);
        BOOST_CHECK_EQUAL(std::string(reinterpret_cast<char*>(read.value()->bytes.data()), read.value()->size), "测tail");
        get.value().stream->consumed(7);
        get.value().stream.reset();
        BOOST_REQUIRE(drive(f.loop, [&] { return !executor(f).usage().concurrentDownloads; }));
    }
}

// 同名内容只按原文字节识别。拒绝后已释放读资格，附件仍然可取。
BOOST_AUTO_TEST_CASE(preview_rejection_and_empty_file_have_distinct_outcomes) {
    for (bool empty : { false, true }) {
        ContentFixture f(true);
        f.start();
        auto token = f.login();
        auto id = node(publishBytes(f, token, empty ? "" : "%PDF-1.7"));
        for (bool head : { true, false }) {
            auto opened = open(f, token, id, head, ContentPurpose::Preview);
            BOOST_REQUIRE(opened);
            auto& value = opened.value();
            if (empty)
                BOOST_CHECK(std::get<PreviewType>(value.presentation) == PreviewType::PlainText);
            else
                BOOST_CHECK(std::holds_alternative<PreviewUnsupported>(value.presentation));
            if (head || !empty) {
                BOOST_CHECK(!value.stream && !value.allowance);
                BOOST_CHECK(!executor(f).blobPinned(value.descriptor.blob.id));
            }
        }
        auto attachment = open(f, token, id);
        BOOST_REQUIRE(attachment && attachment.value().stream);
        BOOST_CHECK(std::holds_alternative<Attachment>(attachment.value().presentation));
    }
}

// 尾部认证数据被改写，长度正确也不能交付类型或正文。
BOOST_AUTO_TEST_CASE(preview_rejects_damaged_first_authenticated_block) {
    ContentFixture f(true);
    f.start();
    auto token = f.login();
    auto id = node(publish(f, token));
    auto initial = open(f, token, id, true);
    BOOST_REQUIRE(initial);
    auto blob = initial.value().descriptor.blob;
    std::fstream file(f.root / ".anof" / blob.storageKey(), std::ios::in | std::ios::out | std::ios::binary);
    file.seekg(-1, std::ios::end);
    int last = file.get();
    BOOST_REQUIRE(last >= 0);
    file.seekp(-1, std::ios::end);
    file.put(static_cast<char>(last ^ 1));
    file.close();
    BOOST_REQUIRE(file);
    for (bool head : { true, false }) {
        auto opened = open(f, token, id, head, ContentPurpose::Preview);
        BOOST_REQUIRE(!opened);
        BOOST_CHECK(opened.error().code == ErrorCode::IntegrityError);
        BOOST_CHECK(!executor(f).blobPinned(blob.id));
        BOOST_CHECK_EQUAL(executor(f).usage().concurrentDownloads, 0U);
    }
}

// 预览不能抢占在途附件。旧流关闭退休后重新接纳，排队的读取取消后也要归还名额。
BOOST_AUTO_TEST_CASE(preview_shares_account_slots_across_devices) {
    TransferPolicySettings settings;
    settings.downloadsPerUser = TransferCount::from(1).value();
    Fixture f(1048576, false, "127.0.0.1", 32, settings);
    f.start();
    auto token = f.login(), device = f.login();
    auto id = node(publish(f, token));
    auto active = open(f, token, id);
    BOOST_REQUIRE(active);
    auto denied = open(f, device, id, false, ContentPurpose::Preview);
    BOOST_REQUIRE(!denied);
    BOOST_CHECK(denied.error().code == ErrorCode::DownloadConcurrencyLimitReached);
    auto head = open(f, device, id, true, ContentPurpose::Preview);
    BOOST_REQUIRE(head && !head.value().stream && !head.value().allowance);
    auto block = std::make_unique<TransferBlock>();
    auto read = pull(f, *active.value().stream, {}, 1, block);
    BOOST_REQUIRE(read && read.value()->bytes[0] == 'a');
    active.value().stream->consumed(1);
    active.value().stream.reset();
    BOOST_REQUIRE(drive(f.loop, [&] { return !executor(f).usage().concurrentDownloads; }));
    auto preview = open(f, device, id, false, ContentPurpose::Preview);
    BOOST_REQUIRE(preview && preview.value().stream);
    block = std::move(read).value();
    unsigned completed = 0;
    auto task = preview.value().stream->pull({}, 1, block, [&](TaskCompletion<OwnedTransferBlock> c) {
        BOOST_CHECK(std::holds_alternative<CancelledBeforeStart>(c.outcome));
        ++completed;
    });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(task));
    BOOST_REQUIRE(std::get<AcceptedTask>(task).handle->cancelBeforeStart() == CancelBeforeStartResult::Cancelled);
    preview.value().stream.reset();
    BOOST_REQUIRE(drive(f.loop, [&] { return completed && !executor(f).usage().concurrentDownloads; }));
    BOOST_CHECK_EQUAL(completed, 1U);
    BOOST_REQUIRE(open(f, token, id));
}

// 已准入的预览持有唯一名额。撤销登录只阻止后续请求，原流可继续读取并正常归还名额。
BOOST_AUTO_TEST_CASE(revoking_other_sessions_preserves_admitted_preview) {
    TransferPolicySettings settings;
    settings.downloadsPerUser = TransferCount::from(1).value();
    Fixture f(1048576, false, "127.0.0.1", 32, settings);
    f.start();
    auto token = f.login(), device = f.login();
    auto id = node(publish(f, token));
    const auto path = "/api/v1/nodes/" + id.toString() + "/preview";
    auto active = open(f, token, id, false, ContentPurpose::Preview);
    BOOST_REQUIRE(active && active.value().stream);
    f.call("POST", "/api/v1/auth/sessions/revoke-others", 204, nullptr, device);
    f.call("GET", path, 401, nullptr, token);
    auto denied = f.call("GET", path, 429, nullptr, device);
    BOOST_CHECK_EQUAL(denied["error"]["code"], "DOWNLOAD_CONCURRENCY_LIMIT_REACHED");
    auto block = std::make_unique<TransferBlock>();
    auto read = pull(f, *active.value().stream, {}, 1, block);
    BOOST_REQUIRE(read && read.value()->bytes[0] == 'a');
    active.value().stream->consumed(1);
    active.value().stream.reset();
    BOOST_REQUIRE(drive(f.loop, [&] { return !executor(f).usage().concurrentDownloads; }));
    BOOST_REQUIRE(open(f, device, id, false, ContentPurpose::Preview));
}

// 远端视频轨要在磁盘线程探测。HEAD 关闭句柄，后续 GET 从指定正文位置读取。
BOOST_AUTO_TEST_CASE(remote_preview_preserves_range_and_releases_lease) {
    for (bool encrypted : { false, true }) {
        ContentFixture f(encrypted);
        f.start();
        auto info = f.server->serverInfo();
        BOOST_CHECK(!info.cookieLogin);
        BOOST_CHECK(info.sessionManagement && info.preview && info.previewQuickTime && info.previewUtf16 && info.shareSave && info.sharing);
        auto token = f.login();
        auto bytes = anof::testing::previewMovie(true, 64000);
        auto id = node(publishBytes(f, token, bytes));
        auto head = open(f, token, id, true, ContentPurpose::Preview);
        BOOST_REQUIRE(head && !head.value().stream);
        auto blob = head.value().descriptor.blob.id;
        BOOST_CHECK(!executor(f).blobPinned(blob));
        BOOST_CHECK(std::get<PreviewType>(head.value().presentation) == PreviewType::QuickTimeVideo);
        auto get = open(f, token, id, false, ContentPurpose::Preview);
        BOOST_REQUIRE(get && get.value().stream);
        auto block = std::make_unique<TransferBlock>();
        auto read = pull(f, *get.value().stream, UploadOffset::from(4).value(), 8, block);
        BOOST_REQUIRE(read);
        BOOST_CHECK_EQUAL(std::string(reinterpret_cast<char*>(read.value()->bytes.data()), read.value()->size), "ftypqt  ");
        get.value().stream->consumed(8);
        get.value().stream.reset();
        BOOST_REQUIRE(drive(f.loop, [&] { return !executor(f).blobPinned(blob) && !executor(f).usage().concurrentDownloads; }));
        if (!encrypted) continue;
        // 只损坏远端轨道所在的最后一块。首块认证成功不能掩盖后续失败。
        std::fstream file(f.root / ".anof" / head.value().descriptor.blob.storageKey(), std::ios::in | std::ios::out | std::ios::binary);
        file.seekg(-1, std::ios::end);
        int last = file.get();
        BOOST_REQUIRE(last >= 0);
        file.seekp(-1, std::ios::end);
        file.put(static_cast<char>(last ^ 1));
        file.close();
        BOOST_REQUIRE(file);
        auto failed = open(f, token, id, false, ContentPurpose::Preview);
        BOOST_CHECK(!failed && failed.error().code == ErrorCode::IntegrityError);
        BOOST_CHECK(!executor(f).blobPinned(blob));
        BOOST_CHECK_EQUAL(executor(f).usage().concurrentDownloads, 0U);
    }
}

// 排队时可取消，启动后由接收方丢弃迟到结果。停机须等待无人接管的流完成清理。
BOOST_AUTO_TEST_CASE(abandoned_preview_completes_once_before_shutdown) {
    {
        Fixture browser(1048576, true);
        browser.start();
        BOOST_CHECK(browser.server->serverInfo().cookieLogin);
    }
    Fixture f;
    f.start();
    auto token = f.login();
    auto id = node(publishBytes(f, token, anof::testing::previewMp3(40000)));
    auto blob = open(f, token, id, true).value().descriptor.blob.id;
    unsigned cancelled = 0, completed = 0;
    auto submit = [&] {
        return f.server->transferDispatcher().submit(context(token), OpenDownloadCommand{ id, false, ContentPurpose::Preview },
                                                     [&](TaskCompletion<OpenedDownload> result) {
                                                         if (std::holds_alternative<CancelledBeforeStart>(result.outcome))
                                                             ++cancelled;
                                                         else {
                                                             auto& value = std::get<Result<OpenedDownload>>(result.outcome);
                                                             BOOST_CHECK(value && value.value().stream);
                                                             ++completed;
                                                         }
                                                     });
    };
    auto first = submit();
    BOOST_REQUIRE(std::get<AcceptedTask>(first).handle->cancelBeforeStart() == CancelBeforeStartResult::Cancelled);
    auto late = submit();
    bool running = false;
    f.loop.queueInLoop([&] {
        running = std::get<AcceptedTask>(late).handle->cancelBeforeStart() == CancelBeforeStartResult::AlreadyRunning;
    });
    BOOST_REQUIRE(drive(f.loop, [&] { return completed != 0; }));
    BOOST_CHECK(running);
    f.server->requestStop();
    BOOST_REQUIRE(drive(f.loop, [&] { return f.server->state() == RuntimeState::Stopped; }));
    BOOST_CHECK_EQUAL(cancelled, 1U);
    BOOST_CHECK_EQUAL(completed, 1U);
    BOOST_CHECK(!executor(f).blobPinned(blob));
    BOOST_CHECK_EQUAL(executor(f).usage().concurrentDownloads, 0U);
}
