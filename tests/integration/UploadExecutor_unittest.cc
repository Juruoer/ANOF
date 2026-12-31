// 检查上传各持久阶段的故障恢复、并发名额和清理责任。

#define BOOST_TEST_MODULE UploadExecutorIntegration
#include <anof/application/drive/CreateDirectory.h>
#include <anof/application/identity/AccountDeletionCleanup.h>
#include <anof/application/identity/AccountService.h>
#include <anof/application/identity/IdentityService.h>
#include <anof/application/ports/AccountDeletionStore.h>
#include <anof/infrastructure/crypto/SodiumSessionTokenCodec.h>
#include <anof/runtime/InstanceIdentity.h>
#include <anof/runtime/UploadExecutor.h>
#include <muduox/net/EventLoop.h>
#include <sys/wait.h>
#include <tests/integration/DriveFixture.h>
#include <tests/integration/FaultFixtureFiles.h>
#include <tests/integration/PlainUploadFixture.h>
#include <tests/integration/TransferFaultStore.h>
#include <tests/support/EventLoopWait.h>
#include <unistd.h>

#include <boost/test/unit_test.hpp>
#include <cerrno>
#include <csignal>
#include <fstream>
#include <future>
#include <utility>
using namespace anof;
using namespace anof::runtime;
namespace {
RequestId request() { return RequestId::parse("12345678-1234-4234-8234-123456789abc").value(); }

/// 在同一实例上装配元数据、磁盘和传输执行器，允许在恢复前布置持久现场。
struct Fixture {
    std::filesystem::path root;
    muduox::net::EventLoop loop;
    MetadataExecutor metadata{ loop };
    DiskExecutor disk{ loop };
    std::optional<PreparedInstance> instance;
    UploadExecutor uploads;
    std::optional<RequestContext> context;
    std::optional<Space> space;
    Fixture(std::function<void(Fixture&)> seed = {}, bool expectRecovery = true, test::CommitFault* fault = nullptr,
            TransferPolicySettings settings = {}, UploadSettings options = {})
        : uploads(loop, metadata, disk, DiskSafetyPolicy{ ByteCount{}, SafetyPercent{} }, settings, options) {
        char pattern[] = "/tmp/anof-upload-runtime-XXXXXX";
        auto* path = mkdtemp(pattern);
        BOOST_REQUIRE(path);
        root = path;
        BOOST_REQUIRE(anof::testing::initializeTestInstance(root));
        {
            auto r = makeInstanceMetadataResources(root / ".anof/metadata.sqlite3");
            BOOST_REQUIRE(r);
            IdentityService service(*r.value().metadata, *r.value().clock, *r.value().identity->ids,
                                    *r.value().identity->issuer, *r.value().identity->invites, nullptr);
            LoginCommand command{ LoginName::parse("administrator").value(),
                                  PasswordInput::parse("fixture-password-only").value(), CredentialMode::Bearer,
                                  AuthenticationSource::ipv4({ 127, 0, 0, 1 }) };
            auto snapshot = service.prepareLogin(command.login);
            BOOST_REQUIRE(snapshot && snapshot.value());
            auto login = service.completeLogin(request(), command, snapshot.value(), true);
            BOOST_REQUIRE(login);
            auto codec = infrastructure::crypto::makeSodiumSessionTokenCodec();
            BOOST_REQUIRE(codec);
            auto digest = codec.value()->digestBearer(login.value().accessToken.view());
            BOOST_REQUIRE(digest);
            context = RequestContext{ { digest.value(), CredentialMode::Bearer }, request() };
            auto read = r.value().metadata->beginRead();
            BOOST_REQUIRE(read);
            auto actor =
                read.value()->authorization().requireActiveSession(context->credential, r.value().clock->now());
            BOOST_REQUIRE(actor);
            auto found = read.value()->spaces().findPrivate(actor.value().userId);
            BOOST_REQUIRE(found && found.value());
            space = *found.value();
        }
        if (seed) seed(*this);
        auto opened = prepareContentInstance(root);
        BOOST_REQUIRE(opened);
        instance.emplace(std::move(opened).value());
        bool m = false, d = false;
        BOOST_REQUIRE(metadata.start(
            [this, fault]() -> Result<MetadataWorkerResources> {
                auto r = makeInstanceMetadataResources(*instance->lease, *instance->protection);
                if (!r) return r.error();
                if (fault) {
                    auto* typed = dynamic_cast<TransferMetadataStore*>(r.value().metadata.get());
                    if (!typed) return ErrorCode::InternalError;
                    r.value().metadata.release();
                    r.value().metadata = std::make_unique<test::TransferFaultStore>(
                        std::unique_ptr<TransferMetadataStore>(typed), *fault);
                }
                return std::move(r).value();
            },
            [&](auto r) {
                BOOST_REQUIRE(r);
                m = true;
            }));
        BOOST_REQUIRE(disk.start(
            [this]() -> Result<std::unique_ptr<TransferFileStore>> {
                return makeInstanceTransferFiles(*instance->lease, *instance->protection);
            },
            [&](auto r) {
                BOOST_REQUIRE(r);
                d = true;
            },
            {}));
        BOOST_REQUIRE(test::waitFor(loop, [&] { return m && d; }));
        bool recovered = false;
        uploads.recover([&](auto r) {
            BOOST_CHECK(bool(r) == expectRecovery);
            recovered = true;
        });
        BOOST_REQUIRE(test::waitFor(loop, [&] { return recovered; }));
    }
    ~Fixture() {
        uploads.requestStop([this] { disk.requestStop(); });
        if (!test::waitFor(loop, [this] { return disk.snapshot().stopped; })) std::terminate();
        metadata.requestStop();
        if (!test::waitFor(loop, [this] { return metadata.snapshot().state == MetadataExecutorState::Stopped; }))
            std::terminate();
        instance.reset();
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
    }
    template <class T, class Command>
    Result<T> run(Command command) {
        std::optional<Result<T>> result;
        auto accepted = uploads.submit(*context, std::move(command), [&](TaskCompletion<T> done) {
            if (auto* value = std::get_if<Result<T>>(&done.outcome))
                result = std::move(*value);
            else
                result = ErrorCode::Retryable;
        });
        BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(accepted));
        BOOST_REQUIRE(test::waitFor(loop, [&] { return result.has_value(); }));
        return std::move(*result);
    }
    CreateUploadCommand command(std::int64_t length = 3) {
        return { OperationId::parse("23456789-1234-4234-8234-123456789abc").value(),
                 { space->id, { space->rootNodeId, "payload" }, FileLength::from(length).value(), {} } };
    }
};
}  // namespace

// 走通登记、分段写入、完成和重放。
BOOST_AUTO_TEST_CASE(create_patch_complete_and_replay) {
    Fixture f;
    auto command = f.command();
    auto created = f.run<UploadCreated>(command);
    BOOST_REQUIRE(created);
    BOOST_CHECK(created.value().disposition == UploadCreateDisposition::Created);
    BOOST_CHECK(created.value().upload.presentation.originalTarget == command.parameters.target);
    BOOST_REQUIRE(std::holds_alternative<SpacePath>(created.value().upload.presentation.targetPath));
    BOOST_CHECK_EQUAL(std::get<SpacePath>(created.value().upload.presentation.targetPath).display(), "/payload");
    auto id = created.value().upload.id;
    auto duplicate = f.run<UploadCreated>(command);
    BOOST_REQUIRE(duplicate);
    BOOST_CHECK(duplicate.value().upload.id == id);
    auto prepared = f.run<PatchPreparation>(PreparePatchCommand{ id, UploadOffset{}, ByteCount::from(3).value() });
    BOOST_REQUIRE(prepared);
    auto stream = std::move(std::get<PreparedPatch>(prepared.value()).stream);
    auto block = std::make_unique<TransferBlock>();
    block->size = 3;
    block->bytes[0] = 'a';
    block->bytes[1] = 'b';
    block->bytes[2] = 'c';
    bool fed = false;
    auto submission = stream->feed(block, [&](auto result) {
        auto& value = std::get<Result<OwnedTransferBlock>>(result.outcome);
        BOOST_REQUIRE(value);
        block = std::move(value).value();
        fed = true;
    });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(submission));
    BOOST_CHECK(!block);
    BOOST_REQUIRE(test::waitFor(f.loop, [&] { return fed; }));
    bool committed = false;
    submission = stream->finish([&](auto done) {
        auto value = std::get<Result<UploadOffset>>(done.outcome);
        BOOST_REQUIRE(value);
        BOOST_CHECK_EQUAL(value.value().value(), 3);
        committed = true;
    });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(submission));
    BOOST_REQUIRE(test::waitFor(f.loop, [&] { return committed; }));
    stream.reset();
    auto completion = f.run<UploadCompletionAccepted>(CompleteUploadCommand{ id, {} });
    BOOST_REQUIRE(completion);
    BOOST_CHECK(completion.value().upload.presentation.originalTarget == command.parameters.target);
    bool published = false;
    for (unsigned i = 0; i < 100 && !published; ++i) {
        auto state = f.run<UploadView>(GetUploadCommand{ id });
        BOOST_REQUIRE(state);
        published = state.value().state == UploadState::Completed;
    }
    BOOST_REQUIRE(published);
    auto storage = f.run<StorageView>(GetStorageCommand{});
    BOOST_REQUIRE(storage);
    BOOST_CHECK_EQUAL(storage.value().accounting.reserved.value(), 0);
    BOOST_CHECK_EQUAL(storage.value().accounting.retained.value(), 3);
    duplicate = f.run<UploadCreated>(command);
    BOOST_REQUIRE(duplicate);
    BOOST_CHECK(duplicate.value().upload.state == UploadState::Completed);
}

// 取消后等清理结束才释放相应预留。
BOOST_AUTO_TEST_CASE(cancel_releases_reservations_only_after_cleanup) {
    Fixture f;
    auto created = f.run<UploadCreated>(f.command());
    BOOST_REQUIRE(created);
    auto id = created.value().upload.id;
    BOOST_REQUIRE(f.run<void>(CancelUploadCommand{ id }));
    bool cleaned = false;
    for (unsigned i = 0; i < 100 && !cleaned; ++i) {
        auto storage = f.run<StorageView>(GetStorageCommand{});
        BOOST_REQUIRE(storage);
        cleaned = storage.value().accounting.reserved.value() == 0;
    }
    BOOST_REQUIRE(cleaned);
    auto state = f.run<UploadView>(GetUploadCommand{ id });
    BOOST_REQUIRE(state);
    BOOST_CHECK(state.value().state == UploadState::Cancelled);
}
namespace {
Upload seedUpload(Fixture& f, UploadState desired, bool object = false, bool shortFile = false,
                  bool badDigest = false, bool confirmedOpen = false,
                  std::function<void(UploadService&, const Upload&)> boundary = {}) {
    auto resources = makeInstanceMetadataResources(f.root / ".anof/metadata.sqlite3");
    BOOST_REQUIRE(resources);
    auto& r = resources.value();
    anof::testing::PlainUploadFixture service(dynamic_cast<TransferMetadataStore&>(*r.metadata), *r.clock, *r.transferIds, *r.nodeIds, *r.contentIds);
    auto finish = [&](const Upload& value) {
        if (boundary) boundary(service, value);
        return value;
    };
    auto command = f.command();
    if (badDigest) command.parameters.expectedSha256 = Sha256::parse(std::string(64, '0')).value();
    auto created = service.create(*f.context, command, ByteCount::from(1048576).value(), {});
    BOOST_REQUIRE(created);
    auto u = created.value().upload;
    if (desired == UploadState::Creating) return finish(u);
    auto fileStore = anof::testing::faultFixtureFiles(f.root);
    BOOST_REQUIRE(std::holds_alternative<std::unique_ptr<TransferFileStore>>(fileStore));
    auto& fs = *std::get<std::unique_ptr<TransferFileStore>>(fileStore);
    auto file = fs.create(u.id);
    BOOST_REQUIRE(std::holds_alternative<OwnedTransferFile>(file));
    auto& handle = *std::get<OwnedTransferFile>(file);
    TransferBlock block;
    block.size = shortFile ? 1 : 3;
    block.bytes[0] = 'a';
    block.bytes[1] = 'b';
    block.bytes[2] = 'c';
    BOOST_REQUIRE(std::holds_alternative<std::monostate>(fs.write(handle, {}, block)));
    BOOST_REQUIRE(std::holds_alternative<std::monostate>(fs.syncData(handle)));
    auto opened = service.opened(u.id, u.generation);
    BOOST_REQUIRE(opened);
    u = opened.value();
    if (desired == UploadState::Open && !shortFile && !confirmedOpen) return finish(u);  // 未提交尾部 3 字节，确认前缀为 0。
    auto patch = service.preparePatch(*f.context, { u.id, {}, ByteCount::from(3).value() });
    BOOST_REQUIRE(patch);
    const auto utcBefore = r.clock->now();
    const auto monotonicBefore = std::chrono::steady_clock::now();
    auto committed = service.commitPatch(*f.context, patch.value());
    const auto utcAfter = r.clock->now();
    BOOST_REQUIRE_MESSAGE(
        committed,
        "commitPatch failed: error_value="
            << (committed ? -1 : static_cast<int>(committed.error().code))
            << " created_us=" << u.createdAt.time_since_epoch().count() << " previous_progress_us="
            << u.lastProgressAt.time_since_epoch().count() << " utc_before_us=" << utcBefore.time_since_epoch().count()
            << " utc_after_us=" << utcAfter.time_since_epoch().count() << " elapsed_us="
            << std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - monotonicBefore)
                   .count());
    u = committed.value();
    if (shortFile || desired == UploadState::Open) return finish(u);
    auto accepted = service.acceptComplete(*f.context, { u.id, {} });
    BOOST_REQUIRE(accepted);
    u = accepted.value();
    if (desired == UploadState::Verifying) return finish(u);
    auto verified = service.recordVerification(
        u.id, u.generation, Sha256::parse("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad").value(),
        request());
    BOOST_REQUIRE(verified);
    u = verified.value();
    if (desired == UploadState::Ready) return finish(u);
    auto intent = service.preparePublish(u.id, u.generation);
    BOOST_REQUIRE(intent);
    u = intent.value();
    std::get<OwnedTransferFile>(file).reset();
    if (object) BOOST_REQUIRE(std::holds_alternative<std::monostate>(fs.publish(u.id, *u.pendingBlobId)));
    return finish(u);
}
}  // namespace

// 恢复时补建空文件并截断未确认的尾部。
BOOST_AUTO_TEST_CASE(recovery_creates_missing_empty_and_truncates_unconfirmed_tail) {
    for (auto state : { UploadState::Creating, UploadState::Open }) {
        std::optional<Upload> seeded;
        Fixture f([&](auto& fixture) { seeded = seedUpload(fixture, state); });
        auto current = f.run<UploadView>(GetUploadCommand{ seeded->id });
        BOOST_REQUIRE(current);
        BOOST_CHECK(current.value().state == UploadState::Open);
        BOOST_CHECK_EQUAL(current.value().offset.value(), 0);
        BOOST_CHECK_EQUAL(std::filesystem::file_size(f.root / ".anof/uploads" / (seeded->id.toString() + ".part")), 0);
    }
}

// 已确认前缀不足时拒绝恢复并保留现场。
BOOST_AUTO_TEST_CASE(recovery_rejects_short_confirmed_prefix_and_preserves_file) {
    std::optional<Upload> seeded;
    Fixture f([&](auto& fixture) { seeded = seedUpload(fixture, UploadState::Open, false, true); }, false);
    BOOST_CHECK_EQUAL(std::filesystem::file_size(f.root / ".anof/uploads" / (seeded->id.toString() + ".part")), 1);
}

// 发布改名前后中断均可恢复提交。
BOOST_AUTO_TEST_CASE(recovery_resumes_committing_before_or_after_rename) {
    for (bool moved : { false, true }) {
        std::optional<Upload> seeded;
        Fixture f([&](auto& fixture) { seeded = seedUpload(fixture, UploadState::Committing, moved); });
        auto current = f.run<UploadView>(GetUploadCommand{ seeded->id });
        BOOST_REQUIRE(current);
        BOOST_CHECK(current.value().state == UploadState::Completed);
        auto storage = f.run<StorageView>(GetStorageCommand{});
        BOOST_REQUIRE(storage);
        BOOST_CHECK_EQUAL(storage.value().accounting.retained.value(), 3);
        BOOST_CHECK_EQUAL(storage.value().accounting.reserved.value(), 0);
    }
}

// 清单出现未知对象时拒绝恢复且不删除文件。
BOOST_AUTO_TEST_CASE(recovery_rejects_unknown_inventory_without_deletion) {
    Fixture f(
        [](auto& fixture) {
            std::ofstream file(fixture.root / ".anof/uploads/unowned");
            file << "keep";
        },
        false);
    BOOST_CHECK_EQUAL(std::filesystem::file_size(f.root / ".anof/uploads/unowned"), 4);
}

// 取消排队中的写入后归还租约并截断尾部。
BOOST_AUTO_TEST_CASE(queued_feed_cancellation_retires_lease_and_truncates_tail) {
    Fixture f;
    auto created = f.run<UploadCreated>(f.command());
    BOOST_REQUIRE(created);
    auto prepared =
        f.run<PatchPreparation>(PreparePatchCommand{ created.value().upload.id, {}, ByteCount::from(3).value() });
    BOOST_REQUIRE(prepared);
    auto stream = std::move(std::get<PreparedPatch>(prepared.value()).stream);
    auto block = std::make_unique<TransferBlock>();
    block->size = 3;
    bool cancelled = false;
    auto task =
        stream->feed(block, [&](auto done) { cancelled = std::holds_alternative<CancelledBeforeStart>(done.outcome); });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(task));
    BOOST_CHECK(std::get<AcceptedTask>(task).handle->cancelBeforeStart() == CancelBeforeStartResult::Cancelled);
    BOOST_REQUIRE(test::waitFor(f.loop, [&] { return cancelled; }));
    stream.reset();
}

// 分段提交不明确时先用独立证据确认偏移再截断。
BOOST_AUTO_TEST_CASE(uncertain_patch_commit_uses_fresh_evidence_before_truncating) {
    for (bool durable : { false, true }) {
        test::CommitFault fault;
        fault.afterCommit = durable;
        Fixture f({}, true, &fault);
        auto created = f.run<UploadCreated>(f.command());
        BOOST_REQUIRE(created);
        auto id = created.value().upload.id;
        auto prepared = f.run<PatchPreparation>(PreparePatchCommand{ id, {}, ByteCount::from(3).value() });
        BOOST_REQUIRE(prepared);
        auto stream = std::move(std::get<PreparedPatch>(prepared.value()).stream);
        auto block = std::make_unique<TransferBlock>();
        block->size = 3;
        bool fed = false;
        BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(stream->feed(block, [&](auto done) {
            BOOST_REQUIRE(std::get<Result<OwnedTransferBlock>>(done.outcome));
            fed = true;
        })));
        BOOST_REQUIRE(test::waitFor(f.loop, [&] { return fed; }));
        fault.armed = true;
        bool finished = false;
        BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(stream->finish([&](auto done) {
            auto result = std::get<Result<UploadOffset>>(done.outcome);
            BOOST_REQUIRE(!result);
            BOOST_CHECK(result.error().code == ErrorCode::CommitOutcomeUnknown);
            finished = true;
        })));
        BOOST_REQUIRE(test::waitFor(f.loop, [&] { return finished; }));
        stream.reset();
        BOOST_CHECK_EQUAL(fault.calls.load(), 1);
        auto row = f.run<UploadView>(GetUploadCommand{ id });
        BOOST_REQUIRE(row);
        BOOST_CHECK_EQUAL(row.value().offset.value(), durable ? 3 : 0);
        BOOST_CHECK_EQUAL(std::filesystem::file_size(f.root / ".anof/uploads" / (id.toString() + ".part")),
                          durable ? 3 : 0);
    }
}

// 就绪后重名仍保留预留，改换目标可继续发布。
BOOST_AUTO_TEST_CASE(ready_name_conflict_keeps_reservation_and_retarget_publishes) {
    std::optional<Upload> seeded;
    Fixture f([&](auto& fixture) { seeded = seedUpload(fixture, UploadState::Ready); });
    bool made = false;
    auto submitted =
        f.metadata.trySubmit(*f.context, { f.space->id, f.space->rootNodeId, "payload" }, [&](auto result) {
            BOOST_REQUIRE(std::get<Result<CreateDirectoryResult>>(result.outcome));
            made = true;
        });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(submitted));
    BOOST_REQUIRE(test::waitFor(f.loop, [&] { return made; }));
    auto conflict = f.run<UploadCompletionAccepted>(CompleteUploadCommand{ seeded->id, {} });
    BOOST_REQUIRE(!conflict);
    BOOST_CHECK(conflict.error().code == ErrorCode::NameConflict);
    auto before = f.run<StorageView>(GetStorageCommand{});
    BOOST_REQUIRE(before);
    BOOST_CHECK_EQUAL(before.value().accounting.reserved.value(), 3);
    BOOST_CHECK(before.value().disk.has_value());
    auto retried = f.run<UploadCompletionAccepted>(
        CompleteUploadCommand{ seeded->id, UploadTarget{ f.space->rootNodeId, "renamed" } });
    BOOST_REQUIRE(retried);
    bool published = false;
    for (unsigned i = 0; i < 100 && !published; ++i) {
        auto row = f.run<UploadView>(GetUploadCommand{ seeded->id });
        BOOST_REQUIRE(row);
        published = row.value().state == UploadState::Completed;
    }
    BOOST_REQUIRE(published);
}

// 校验失败不得发布，清理后归还容量。
BOOST_AUTO_TEST_CASE(checksum_mismatch_fails_without_publishing_and_releases_after_cleanup) {
    std::optional<Upload> seeded;
    Fixture f([&](auto& fixture) { seeded = seedUpload(fixture, UploadState::Verifying, false, false, true); });
    bool failed = false;
    for (unsigned i = 0; i < 100 && !failed; ++i) {
        auto row = f.run<UploadView>(GetUploadCommand{ seeded->id });
        BOOST_REQUIRE(row);
        failed = row.value().state == UploadState::Failed;
        if (failed) BOOST_CHECK(row.value().lastError == TransferFailure::ChecksumMismatch);
    }
    BOOST_REQUIRE(failed);
    bool released = false;
    for (unsigned i = 0; i < 100 && !released; ++i) {
        auto budget = f.run<StorageView>(GetStorageCommand{});
        BOOST_REQUIRE(budget);
        BOOST_CHECK_EQUAL(budget.value().accounting.retained.value(), 0);
        released = budget.value().accounting.reserved.value() == 0;
    }
    BOOST_REQUIRE(released);
}

// 已取消的排队任务到回调结束前仍占控制名额。
BOOST_AUTO_TEST_CASE(control_capacity_counts_queued_cancellations_until_callback_retirement) {
    Fixture f;
    unsigned completions = 0;
    std::vector<std::unique_ptr<TaskHandle>> handles;
    for (unsigned i = 0; i < 128; ++i) {
        auto submitted = f.uploads.submit(*f.context, GetStorageCommand{}, [&](auto done) {
            BOOST_CHECK(std::holds_alternative<CancelledBeforeStart>(done.outcome));
            ++completions;
        });
        BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(submitted));
        handles.push_back(std::move(std::get<AcceptedTask>(submitted).handle));
    }
    auto rejected = f.uploads.submit(*f.context, GetStorageCommand{}, [](auto) {});
    BOOST_REQUIRE(std::holds_alternative<SubmitError>(rejected));
    BOOST_CHECK(std::get<SubmitError>(rejected) == SubmitError::QueueFull);
    for (auto& handle : handles) BOOST_CHECK(handle->cancelBeforeStart() == CancelBeforeStartResult::Cancelled);
    BOOST_CHECK_EQUAL(completions, 0);
    BOOST_REQUIRE(test::waitFor(f.loop, [&] { return completions == 128; }));
    BOOST_REQUIRE(f.run<StorageView>(GetStorageCommand{}));
}

// 分段准备排队时停机不能交付可用的写入流。
BOOST_AUTO_TEST_CASE(stop_during_queued_patch_preparation_cannot_create_a_live_stream) {
    Fixture f;
    auto created = f.run<UploadCreated>(f.command());
    BOOST_REQUIRE(created);
    bool completed = false, stopped = false;
    auto task = f.uploads.submit(
        *f.context, PreparePatchCommand{ created.value().upload.id, {}, ByteCount::from(3).value() }, [&](auto done) {
            auto& result = std::get<Result<PatchPreparation>>(done.outcome);
            BOOST_CHECK(!result);
            completed = true;
        });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(task));
    f.uploads.requestStop([&] {
        stopped = true;
        f.disk.requestStop();
    });
    BOOST_REQUIRE(test::waitFor(f.loop, [&] { return completed && stopped && f.disk.snapshot().stopped; }));
}

// 计费不符时拒绝恢复且不重置预算。
BOOST_AUTO_TEST_CASE(recovery_rejects_accounting_mismatch_without_resetting_budget) {
    anof::testing::drive::Fixture f;
    {
        auto tx = f.store().beginTransferWrite();
        BOOST_REQUIRE(tx);
        BOOST_REQUIRE(tx.value()->storage().reserve(ByteCount::from(3).value()));
        BOOST_REQUIRE(tx.value()->commit());
    }
    f.resources = {};
    auto opened = prepareContentInstance(f.root);
    BOOST_REQUIRE(!opened);
    BOOST_CHECK(opened.error().code == ErrorCode::IntegrityError);
    BOOST_REQUIRE(anof::testing::acquireTestLease(f.root));
    auto r = makeInstanceMetadataResources(f.root / ".anof/metadata.sqlite3");
    BOOST_REQUIRE(r);
    auto& store = dynamic_cast<TransferMetadataStore&>(*r.value().metadata);
    auto read = store.beginTransferRead();
    BOOST_REQUIRE(read);
    auto accounting = read.value()->storage().get();
    BOOST_REQUIRE(accounting);
    BOOST_CHECK_EQUAL(accounting.value().reserved.value(), 3);
}

// 在启动任何worker前fork；子进程用真实端口达到持久边界后SIGKILL，不执行资源析构。
// 父进程重新打开SQLite/文件并执行生产恢复；这验证进程崩溃，不模拟硬件掉电。

// 在各持久化边界强杀子进程，重启后不得重复计费。
BOOST_AUTO_TEST_CASE(process_death_at_durable_boundaries_recovers_without_double_accounting) {
    enum class Boundary { Creating,
                          Tail,
                          Offset,
                          Verifying,
                          Ready,
                          Intent,
                          Renamed,
                          Published,
                          Cancelled,
                          Unlinked,
                          Cleaned };
    for (auto boundary : { Boundary::Creating, Boundary::Tail, Boundary::Offset, Boundary::Verifying,
                           Boundary::Ready, Boundary::Intent, Boundary::Renamed, Boundary::Published,
                           Boundary::Cancelled, Boundary::Unlinked, Boundary::Cleaned }) {
        BOOST_TEST_CONTEXT("boundary " << static_cast<int>(boundary)) {
            std::optional<Upload> before;
            Fixture f([&](auto& fixture) {
                const auto pid = fork();
                BOOST_REQUIRE(pid >= 0);
                if (pid == 0) {
                    try {
                        auto desired = UploadState::Open;
                        if (boundary == Boundary::Creating) desired = UploadState::Creating;
                        if (boundary == Boundary::Verifying) desired = UploadState::Verifying;
                        if (boundary == Boundary::Ready) desired = UploadState::Ready;
                        if (boundary == Boundary::Intent || boundary == Boundary::Renamed ||
                            boundary == Boundary::Published) desired = UploadState::Committing;
                        seedUpload(fixture, desired,
                                   boundary == Boundary::Renamed || boundary == Boundary::Published,
                                   false, false, boundary != Boundary::Tail,
                                   [&](UploadService& service, const Upload& upload) {
                                       if (boundary == Boundary::Published) {
                                           auto moved = service.markObject(upload.id, upload.generation);
                                           BOOST_REQUIRE(moved);
                                           BOOST_REQUIRE(service.commitPublish(upload.id, moved.value().generation, request()));
                                       }
                                       if (boundary == Boundary::Cancelled || boundary == Boundary::Unlinked ||
                                           boundary == Boundary::Cleaned) {
                                           auto cancelled = service.cancel(*fixture.context, upload.id);
                                           BOOST_REQUIRE(cancelled);
                                           if (boundary != Boundary::Cancelled) {
                                               auto opened = anof::testing::faultFixtureFiles(fixture.root);
                                               BOOST_REQUIRE(std::holds_alternative<std::unique_ptr<TransferFileStore>>(opened));
                                               auto& files = *std::get<std::unique_ptr<TransferFileStore>>(opened);
                                               BOOST_REQUIRE(std::holds_alternative<std::monostate>(
                                                   files.removeAndSync(TemporaryFile{ upload.id })));
                                               if (boundary == Boundary::Cleaned)
                                                   BOOST_REQUIRE(service.confirmCleanup(upload.id, cancelled.value().generation));
                                           }
                                       }
                                       // 不运行子进程析构和正常停机清理，让父进程面对该持久化边界的原始现场。
                                       ::kill(::getpid(), SIGKILL);
                                       _exit(91);
                                   });
                    } catch (...) {
                        _exit(92);
                    }
                    _exit(93);
                }
                int status = 0;
                pid_t waited;
                do {
                    waited = waitpid(pid, &status, 0);
                } while (waited < 0 && errno == EINTR);
                BOOST_REQUIRE_EQUAL(waited, pid);
                BOOST_REQUIRE_MESSAGE(WIFSIGNALED(status), "child failed before planned SIGKILL: wait_status=" << status
                                                                                                               << " exit_code=" << (WIFEXITED(status) ? WEXITSTATUS(status) : -1));
                // 必须确认子进程到达预定中断点，断言失败或其他异常退出不算成功注入。
                BOOST_REQUIRE_EQUAL(WTERMSIG(status), SIGKILL);
                auto resources = makeInstanceMetadataResources(fixture.root / ".anof/metadata.sqlite3");
                BOOST_REQUIRE(resources);
                auto& r = resources.value();
                UploadService service(dynamic_cast<TransferMetadataStore&>(*r.metadata), *r.clock,
                                      *r.transferIds, *r.nodeIds, *r.contentIds);
                auto replay = service.findReplay(*fixture.context, fixture.command());
                BOOST_REQUIRE(replay && replay.value());
                before = *replay.value();
            });
            auto current = f.run<UploadView>(GetUploadCommand{ before->id });
            BOOST_REQUIRE(current);
            if (boundary == Boundary::Ready) {
                BOOST_REQUIRE(current.value().state == UploadState::Ready);
                auto retained = f.run<StorageView>(GetStorageCommand{});
                BOOST_REQUIRE(retained);
                BOOST_CHECK_EQUAL(retained.value().accounting.reserved.value(), 3);
                BOOST_REQUIRE(f.run<UploadCompletionAccepted>(CompleteUploadCommand{ before->id, {} }));
            }
            // VERIFYING恢复只保证重新入队，READY须显式complete；不把ready通知当成发布完成。
            if (boundary == Boundary::Verifying || boundary == Boundary::Ready) {
                for (unsigned i = 0; i < 200 && current.value().state != UploadState::Completed; ++i) {
                    current = f.run<UploadView>(GetUploadCommand{ before->id });
                    BOOST_REQUIRE(current);
                }
            }
            const bool cancelled = boundary == Boundary::Cancelled || boundary == Boundary::Unlinked ||
                                   boundary == Boundary::Cleaned;
            const bool open = boundary == Boundary::Creating || boundary == Boundary::Tail ||
                              boundary == Boundary::Offset;
            BOOST_CHECK(current.value().state == (cancelled ? UploadState::Cancelled : open ? UploadState::Open
                                                                                            : UploadState::Completed));
            auto storage = f.run<StorageView>(GetStorageCommand{});
            BOOST_REQUIRE(storage);
            BOOST_CHECK_EQUAL(storage.value().accounting.reserved.value(), open ? 3 : 0);
            BOOST_CHECK_EQUAL(storage.value().accounting.retained.value(), (!open && !cancelled) ? 3 : 0);
            if (open) {
                const auto size = boundary == Boundary::Offset ? 3 : 0;
                BOOST_CHECK_EQUAL(current.value().offset.value(), size);
                BOOST_CHECK_EQUAL(std::filesystem::file_size(
                                      f.root / ".anof/uploads" / (before->id.toString() + ".part")),
                                  size);
            } else if (!cancelled) {
                auto replay = f.run<UploadCreated>(f.command());
                BOOST_REQUIRE(replay);
                BOOST_CHECK(replay.value().upload.resultNodeId == current.value().resultNodeId);
                if (before->resultNodeId) BOOST_CHECK(before->resultNodeId == current.value().resultNodeId);
            } else {
                BOOST_CHECK(!std::filesystem::exists(f.root / ".anof/uploads" / (before->id.toString() + ".part")));
            }
        }
    }
}

// 写入结果无法呈现时返回未知，重放可找回结果。
BOOST_AUTO_TEST_CASE(mutation_presentation_failure_is_unknown_and_replay_recovers) {
    test::CommitFault fault;
    Fixture f({}, true, &fault);
    fault.failBrowseAfterCommit = true;
    auto command = f.command(0);
    auto created = f.run<UploadCreated>(command);
    BOOST_REQUIRE(!created);
    BOOST_CHECK(created.error().code == ErrorCode::CommitOutcomeUnknown);
    auto replay = f.run<UploadCreated>(command);
    BOOST_REQUIRE(!replay);
    BOOST_CHECK(replay.error().code == ErrorCode::CommitOutcomeUnknown);
    fault.failBrowseReads = false;
    replay = f.run<UploadCreated>(command);
    BOOST_REQUIRE(replay);
    BOOST_CHECK(replay.value().disposition == UploadCreateDisposition::Existing);
    const auto id = replay.value().upload.id;
    fault.failBrowseAfterCommit = true;
    auto complete = f.run<UploadCompletionAccepted>(CompleteUploadCommand{ id, {} });
    BOOST_REQUIRE(!complete);
    BOOST_CHECK(complete.error().code == ErrorCode::CommitOutcomeUnknown);
    fault.failBrowseReads = false;
    auto observed = f.run<UploadView>(GetUploadCommand{ id });
    BOOST_REQUIRE(observed);
    bool published = observed.value().state == UploadState::Completed;
    for (unsigned i = 0; i < 100 && !published; ++i) {
        observed = f.run<UploadView>(GetUploadCommand{ id });
        BOOST_REQUIRE(observed);
        published = observed.value().state == UploadState::Completed;
    }
    BOOST_REQUIRE(published);
    replay = f.run<UploadCreated>(command);
    BOOST_REQUIRE(replay);
    BOOST_CHECK(replay.value().upload.id == id);
    BOOST_CHECK(replay.value().upload.state == UploadState::Completed);
}

namespace {
/// 区分候选文件已移动、内容损坏和删除待记账，三者需要不同的注销恢复依据。
enum class Candidate { Moved,
                       Corrupt,
                       RemovedBeforeConfirmation };
UserProfile enterNewMember(Fixture& seed, MetadataWorkerResources& r, const char* name, const char* password,
                           AuthenticationSource source) {
    IdentityService ids(*r.metadata, *r.clock, *r.identity->ids, *r.identity->issuer, *r.identity->invites, nullptr);
    auto invite = seed.instance ? anof::testing::issueTestInvite(*seed.instance->lease, *seed.context)
                                : anof::testing::issueTestInvite(seed.root, *seed.context);
    BOOST_REQUIRE(invite);
    RegisterCommand registration{ LoginName::parse(name).value(), DisplayName::parse("Member").value(),
                                  PasswordInput::parse(password).value(), InviteTokenText::parse(invite.value().token.view()).value(), source };
    auto crypto = makeInstancePasswordResources();
    BOOST_REQUIRE(crypto);
    auto hash = crypto.value().hasher->hash(registration.password);
    BOOST_REQUIRE(hash);
    auto member = ids.registerUser(request(), registration, std::move(hash).value());
    BOOST_REQUIRE(member);
    LoginCommand login{ registration.login, PasswordInput::parse(password).value(), CredentialMode::Bearer, source };
    auto snapshot = ids.prepareLogin(login.login);
    BOOST_REQUIRE(snapshot);
    auto session = ids.completeLogin(request(), login, snapshot.value(), true);
    BOOST_REQUIRE(session);
    auto codec = infrastructure::crypto::makeSodiumSessionTokenCodec();
    BOOST_REQUIRE(codec);
    auto digest = codec.value()->digestBearer(session.value().accessToken.view());
    BOOST_REQUIRE(digest);
    seed.context = RequestContext{ { digest.value(), CredentialMode::Bearer }, request() };
    auto read = r.metadata->beginRead();
    BOOST_REQUIRE(read);
    auto space = read.value()->spaces().findPrivate(member.value().id);
    BOOST_REQUIRE(space && space.value());
    seed.space = space.value();
    return member.value();
}
void recoverDeletingMember(Candidate candidate) {
    const bool corruptCandidate = candidate == Candidate::Corrupt;
    std::optional<UserId> target;
    std::optional<Upload> pending;
    UploadSettings options;
    options.scanBatch = PageSize::from(1).value();
    std::vector<UploadId> extra;
    Fixture f([&](Fixture& seed) {
        auto resources = makeInstanceMetadataResources(seed.root / ".anof/metadata.sqlite3");
        BOOST_REQUIRE(resources);
        auto& r = resources.value();
        auto source = AuthenticationSource::ipv4({ 127, 0, 0, 4 });
        auto member = enterNewMember(seed, r, "retiring_user", "retiring-password", source);
        target = member.id;
        pending = seedUpload(seed, UploadState::Committing, !corruptCandidate);
        if (corruptCandidate) {
            auto fs = anof::testing::faultFixtureFiles(seed.root);
            auto& files = *std::get<std::unique_ptr<TransferFileStore>>(fs);
            auto opened = files.open(TemporaryFile{ pending->id }, true);
            BOOST_REQUIRE(std::holds_alternative<OwnedTransferFile>(opened));
            auto& handle = *std::get<OwnedTransferFile>(opened);
            TransferBlock changed;
            changed.size = 1;
            changed.bytes[0] = 'x';
            BOOST_REQUIRE(std::holds_alternative<std::monostate>(files.write(handle, {}, changed)));
            BOOST_REQUIRE(std::holds_alternative<std::monostate>(files.syncData(handle)));
            std::get<OwnedTransferFile>(opened).reset();
            BOOST_REQUIRE(std::holds_alternative<std::monostate>(files.publish(pending->id, *pending->pendingBlobId)));
        }

        if (candidate == Candidate::Moved) {
            UploadService service(dynamic_cast<TransferMetadataStore&>(*r.metadata), *r.clock, *r.transferIds, *r.nodeIds, *r.contentIds);
            for (char digit : std::string("12")) {
                auto cmd = seed.command();
                auto key = cmd.clientUploadId.toString();
                key.back() = digit;
                cmd.clientUploadId = OperationId::parse(key).value();
                auto created = service.create(*seed.context, cmd, ByteCount::from(1048576).value(), {});
                BOOST_REQUIRE(created);
                extra.push_back(created.value().upload.id);
            }
        }
        AccountService accounts(*r.metadata, *r.clock);
        RequestAccountDeletion cmd{ DeleteOwnAccount{}, UserCondition{ *target, member.revision },
                                    PasswordInput::parse("retiring-password").value(), source };
        auto prepared = accounts.prepareDeletion(*seed.context, cmd);
        BOOST_REQUIRE(prepared);
        BOOST_REQUIRE(accounts.completeDeletion(*seed.context, cmd, prepared.value(), true));
        if (candidate == Candidate::RemovedBeforeConfirmation) {
            auto& store = dynamic_cast<AccountDeletionStore&>(*r.metadata);
            UploadService service(store, *r.clock, *r.transferIds, *r.nodeIds, *r.contentIds);
            auto current = service.read(pending->id);
            BOOST_REQUIRE(current && current.value().cancelRequested);
            auto marked = service.markObject(pending->id, current.value().generation);
            BOOST_REQUIRE(marked);
            auto terminal = service.terminate(pending->id, marked.value().generation, UploadState::Cancelled,
                                              TransferFailure::UserDisabled, request());
            BOOST_REQUIRE(terminal && terminal.value().cleanupPending);
            auto fs = anof::testing::faultFixtureFiles(seed.root);
            auto& files = *std::get<std::unique_ptr<TransferFileStore>>(fs);
            BOOST_REQUIRE(std::holds_alternative<std::monostate>(files.removeAndSync(ObjectFile{ *pending->pendingBlobId })));
            auto readTask = store.beginDeletionRead();
            BOOST_REQUIRE(readTask);
            auto task = readTask.value()->deletions().findTask(*target);
            BOOST_REQUIRE(task && task.value());
            readTask.value().reset();
            auto failed = advanceAccountDeletionBatch(store, *task.value(), r.clock->now(), ErrorCode::Retryable);
            BOOST_REQUIRE(!failed && failed.error().code == ErrorCode::Retryable);
            auto inspect = store.beginDeletionRead();
            BOOST_REQUIRE(inspect);
            auto persisted = inspect.value()->deletions().findTask(*target);
            BOOST_REQUIRE(persisted && persisted.value());
            auto blocked = std::get_if<BlockedDeletion>(&persisted.value()->status.progress);
            BOOST_REQUIRE(blocked && blocked->reason == DeletionBlockReason::StorageUnavailable);
        }
    },
              true, nullptr, {}, options);
    auto r = makeInstanceMetadataResources(f.root / ".anof/metadata.sqlite3");
    BOOST_REQUIRE(r);
    auto& store = dynamic_cast<AccountDeletionStore&>(*r.value().metadata);
    BOOST_REQUIRE(test::waitFor(f.loop, [&] {
        auto view = store.beginDeletionRead();
        BOOST_REQUIRE(view);
        if (corruptCandidate) {
            auto task = view.value()->deletions().findTask(*target);
            BOOST_REQUIRE(task && task.value());
            auto* blocked = std::get_if<BlockedDeletion>(&task.value()->status.progress);
            return blocked && blocked->phase == DeletionPhase::Transfers &&
                   blocked->reason == DeletionBlockReason::IntegrityError;
        }
        auto state = view.value()->deletions().lifecycle(*target);
        BOOST_REQUIRE(state);
        return state.value() == AccountLifecycle::Deleted; }, 10));
    auto read = store.beginDeletionRead();
    BOOST_REQUIRE(read);
    for (auto id : extra) {
        auto row = read.value()->uploads().find(id);
        BOOST_REQUIRE(row && row.value());
        BOOST_CHECK(row.value()->state == UploadState::Cancelled);
        BOOST_CHECK(!row.value()->cleanupPending);
    }
    auto upload = read.value()->uploads().find(pending->id);
    BOOST_REQUIRE(upload && upload.value());
    BOOST_CHECK(!upload.value()->resultNodeId);
    auto fs = anof::testing::faultFixtureFiles(f.root);
    auto object = std::get<std::unique_ptr<TransferFileStore>>(std::move(fs))->open(ObjectFile{ *pending->pendingBlobId }, false);
    if (corruptCandidate) {
        BOOST_CHECK(upload.value()->state == UploadState::Committing);
        BOOST_CHECK(std::holds_alternative<OwnedTransferFile>(object));
    } else {
        BOOST_CHECK(upload.value()->state == UploadState::Cancelled);
        BOOST_CHECK(!upload.value()->cleanupPending);
        BOOST_REQUIRE(std::holds_alternative<TransferFileError>(object));
        BOOST_CHECK(std::get<TransferFileError>(object) == TransferFileError::NotFound);
    }
}
}  // namespace

// 注销完成前须先处理已移动的候选文件。
BOOST_AUTO_TEST_CASE(recovery_retires_moved_candidate_before_completing_account_deletion) {
    recoverDeletingMember(Candidate::Moved);
}

// 注销时保留损坏的候选文件并标记传输受阻。
BOOST_AUTO_TEST_CASE(deletion_preserves_corrupt_candidate_and_reports_blocked_transfers) {
    recoverDeletingMember(Candidate::Corrupt);
}

// 文件已删除但计费未确认时可继续注销。
BOOST_AUTO_TEST_CASE(deletion_resumes_blocked_transfer_after_unlink_before_accounting_confirmation) {
    recoverDeletingMember(Candidate::RemovedBeforeConfirmation);
}

// 调整策略时已占用的写入名额仍须计入。
BOOST_AUTO_TEST_CASE(policy_updates_and_held_patch_slots) {
    Fixture f;
    auto view = f.run<UploadConcurrencyView>(GetUploadConcurrency{});
    BOOST_REQUIRE(view);
    auto user = view.value().tag.user;
    auto set = [&](TransferCount count) {
        return f.run<UploadConcurrencyView>(SetUploadConcurrency{ user, view.value().tag, count });
    };
    auto before = view.value().tag;
    view = set(TransferCount::from(3).value());
    BOOST_REQUIRE(view);
    auto stale = f.run<UploadConcurrencyView>(SetUploadConcurrency{ user, before, {} });
    BOOST_REQUIRE(!stale);
    BOOST_CHECK(stale.error().code == ErrorCode::PreconditionFailed);
    auto defaults = f.run<RateDefaultsView>(GetRateDefaults{});
    auto rates = f.run<UserRatesView>(GetUserRates{});
    BOOST_REQUIRE(defaults && rates);
    auto create = [&](char digit) {
        auto cmd = f.command();
        auto key = cmd.clientUploadId.toString();
        key.back() = digit;
        cmd.clientUploadId = OperationId::parse(key).value();
        cmd.parameters.target.name += digit;
        return f.run<UploadCreated>(cmd).value().upload.id;
    };
    auto open = [&](UploadId id) {
        return f.run<PatchPreparation>(PreparePatchCommand{ id, {}, ByteCount::from(3).value() });
    };
    auto a = create('1'), b = create('2'), c = create('3'), d = create('4');
    auto first = open(a), second = open(b), third = open(c);
    BOOST_REQUIRE(first && second && third);
    auto busy = open(a), full = open(d);
    BOOST_REQUIRE(!busy && !full);
    BOOST_CHECK(busy.error().code == ErrorCode::UploadBusy);
    BOOST_CHECK(full.error().code == ErrorCode::UploadConcurrencyLimitReached);
    auto& allowance = *std::get<PreparedPatch>(first.value()).allowance;
    BOOST_REQUIRE_EQUAL(allowance.acquire(65536, {}), 65536U);
    allowance.settle(65536);
    defaults = f.run<RateDefaultsView>(SetRateDefaults{ defaults.value().tag, { TransferRate::from(1).value(), {} } });
    BOOST_REQUIRE(defaults);
    auto grant = allowance.acquire(65536, [] {});
    BOOST_CHECK_LE(grant, 1024U);
    if (grant) allowance.settle(grant);
    auto invalid = f.run<UserRatesView>(SetUserRates{ user, rates.value().tag, {} });
    BOOST_REQUIRE(!invalid);
    BOOST_CHECK(invalid.error().code == ErrorCode::PreconditionFailed);
    rates = f.run<UserRatesView>(GetUserRates{ user });
    BOOST_REQUIRE(rates);
    BOOST_REQUIRE(f.run<UserRatesView>(SetUserRates{ user, rates.value().tag, { TransferRate{}, {} } }));
    auto& other = *std::get<PreparedPatch>(second.value()).allowance;
    BOOST_REQUIRE_EQUAL(other.acquire(65536, {}), 65536U);
    other.settle(65536);

    view = set(TransferCount::from(1).value());
    BOOST_REQUIRE(view);
    // 持住文件线程，使已取消的三条 PATCH 都停在真实关闭前。
    std::promise<void> release;
    auto gate = release.get_future().share();
    auto job = f.disk.submit([gate](auto&) -> Result<void> { gate.wait(); return {}; }, [](auto) {});
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(job));
    std::get<PreparedPatch>(first.value()).stream->cancel();
    std::get<PreparedPatch>(second.value()).stream->cancel();
    std::get<PreparedPatch>(third.value()).stream->cancel();
    auto retiring = open(d);
    release.set_value();
    BOOST_REQUIRE(!retiring);
    BOOST_CHECK(retiring.error().code == ErrorCode::UploadConcurrencyLimitReached);
}

// 登记上传的上限和分段并发名额独立生效。
BOOST_AUTO_TEST_CASE(upload_registration_limits_and_patch_slots_are_independent) {
    UploadSettings options;
    options.capacity.activeUser = UserActiveLimit::from(32).value();
    options.capacity.activeInstance = InstanceActiveLimit::from(64).value();
    options.scanBatch = PageSize::from(2).value();
    Fixture f({}, true, nullptr, {}, options);
    const auto admin = f.context;
    auto registerMember = [&](const char* name) {
        auto resources = makeInstanceMetadataResources(f.root / ".anof/metadata.sqlite3");
        BOOST_REQUIRE(resources);
        f.context = admin;
        enterNewMember(f, resources.value(), name, "fixture-password-only", AuthenticationSource::ipv4({ 127, 0, 0, 4 }));
    };
    auto create = [&](unsigned i) {
        auto command = f.command();
        auto key = command.clientUploadId.toString();
        constexpr char digits[] = "0123456789abcdef";
        key[key.size() - 2] = digits[i / 16];
        key.back() = digits[i % 16];
        command.clientUploadId = OperationId::parse(key).value();
        command.parameters.target.name += std::to_string(i);
        return f.run<UploadCreated>(command);
    };
    std::vector<UploadId> uploads;
    for (unsigned i = 0; i < 32; ++i) {
        auto created = create(i);
        BOOST_REQUIRE(created);
        uploads.push_back(created.value().upload.id);
    }
    auto denied = create(32);
    BOOST_REQUIRE(!denied);
    BOOST_CHECK(denied.error().code == ErrorCode::UserActiveUploadLimit);
    {
        auto open = [&](UploadId id) {
            return f.run<PatchPreparation>(PreparePatchCommand{ id, {}, ByteCount::from(3).value() });
        };
        auto first = open(uploads[0]), second = open(uploads[1]);
        BOOST_REQUIRE(first && second);
        auto third = open(uploads[2]);
        BOOST_REQUIRE(!third);
        BOOST_CHECK(third.error().code == ErrorCode::UploadConcurrencyLimitReached);
    }

    registerMember("second_user");
    for (unsigned i = 0; i < 31; ++i) BOOST_REQUIRE(create(i));
    registerMember("third_user");
    auto last = create(0);
    BOOST_REQUIRE(last);
    denied = create(1);
    BOOST_REQUIRE(!denied);
    BOOST_CHECK(denied.error().code == ErrorCode::InstanceActiveUploadLimit);
    BOOST_REQUIRE(f.run<void>(CancelUploadCommand{ last.value().upload.id }));
    BOOST_REQUIRE(create(1));
}

// 下载策略独立校验版本，提交结果不明时重新核实。
BOOST_AUTO_TEST_CASE(download_policy_is_independent_conditional_and_reconciled_after_unknown_commit) {
    test::CommitFault fault;
    Fixture f({}, true, &fault);
    auto upload = f.run<UploadConcurrencyView>(GetUploadConcurrency{});
    auto initial = f.run<DownloadConcurrencyView>(GetDownloadConcurrency{});
    BOOST_REQUIRE(upload && initial);
    auto id = initial.value().tag.user;
    auto put = [&](TransferPolicyCondition tag, std::optional<TransferCount> value) {
        return f.run<DownloadConcurrencyView>(SetDownloadConcurrency{ id, tag, value });
    };
    auto wrong = put(upload.value().tag, {});
    BOOST_REQUIRE(!wrong);
    BOOST_CHECK(wrong.error().code == ErrorCode::PreconditionFailed);
    // 请求超过实例下载上限，保留账户覆盖值，但实际只允许实例上限。
    auto changed = put(initial.value().tag, TransferCount::from(9).value());
    BOOST_REQUIRE(changed);
    BOOST_REQUIRE(changed.value().overrideValue);
    BOOST_CHECK_EQUAL(changed.value().overrideValue->value(), 9);
    BOOST_CHECK_EQUAL(changed.value().effective.value(), 8);
    BOOST_CHECK_EQUAL(changed.value().tag.revision.value(), 2);
    auto stale = put(initial.value().tag, changed.value().overrideValue);
    BOOST_REQUIRE(!stale);
    BOOST_CHECK(stale.error().code == ErrorCode::PreconditionFailed);
    fault.armed = true;
    auto uncertain = put(changed.value().tag, {});
    BOOST_REQUIRE(!uncertain);
    BOOST_CHECK(uncertain.error().code == ErrorCode::CommitOutcomeUnknown);
    auto current = f.run<DownloadConcurrencyView>(GetDownloadConcurrency{ id });
    BOOST_REQUIRE(current);
    BOOST_CHECK_EQUAL(current.value().tag.revision.value(), 3);
    BOOST_CHECK_EQUAL(current.value().effective.value(), 4);
    BOOST_CHECK(!current.value().overrideValue);
    BOOST_CHECK_EQUAL(fault.calls.load(), 1U);
    auto unchanged = f.run<UploadConcurrencyView>(GetUploadConcurrency{});
    BOOST_REQUIRE(unchanged);
    BOOST_CHECK(unchanged.value().tag.revision == upload.value().tag.revision);
}

// 历史满时登记前仅尝试一次清理，既有到期时间不变。
BOOST_AUTO_TEST_CASE(full_history_prunes_once_before_registration_and_preserves_existing_deadlines) {
    Fixture f;
    auto resources = makeInstanceMetadataResources(f.root / ".anof/metadata.sqlite3");
    BOOST_REQUIRE(resources);
    auto& r = resources.value();
    struct FixedClock final : Clock {
        UtcTime time;
        UtcTime now() const override { return time; }
    } clock;
    clock.time = r.clock->now();
    test::CommitFault fault;
    auto connection = r.reopenTransfer();
    BOOST_REQUIRE(connection);
    test::TransferFaultStore store(std::move(connection).value(), fault);
    UploadSettings options;
    options.time.idle = UploadDays::from(2).value();
    options.time.retention = UploadDays::from(1).value();
    options.capacity.recordsUser = UploadRecordLimit::from(2).value();
    options.pruneBatch = PageSize::from(1).value();
    UploadService original(store, clock, *r.transferIds, *r.nodeIds, *r.contentIds, {}, options);
    auto create = [&](UploadService& service, char key) {
        auto cmd = f.command();
        auto text = cmd.clientUploadId.toString();
        text.back() = key;
        cmd.clientUploadId = OperationId::parse(text).value();
        return service.create(*f.context, cmd, ByteCount::from(1048576).value(), {});
    };
    auto first = create(original, '1'), second = create(original, '2');
    BOOST_REQUIRE(first && second);
    auto replay = create(original, '1');
    BOOST_REQUIRE(replay && !replay.value().inserted);
    options.time.idle = UploadDays::from(1).value();
    options.capacity.recordsUser = UploadRecordLimit::from(1).value();
    UploadService reduced(store, clock, *r.transferIds, *r.nodeIds, *r.contentIds, {}, options);
    for (auto* row : { &first.value().upload, &second.value().upload }) {
        auto terminal = reduced.cancel(*f.context, row->id);
        BOOST_REQUIRE(terminal && terminal.value().forgetAfter);
        BOOST_CHECK(terminal.value().expiresAt == clock.time + std::chrono::hours(48));
        BOOST_CHECK(*terminal.value().forgetAfter == clock.time + std::chrono::hours(24));
        BOOST_REQUIRE(reduced.confirmCleanup(row->id, terminal.value().generation));
    }
    auto blocked = create(reduced, '3');
    BOOST_REQUIRE(!blocked);
    BOOST_CHECK(blocked.error().code == ErrorCode::UserUploadRecordLimit);
    clock.time += std::chrono::hours(24);
    blocked = create(reduced, '3');
    BOOST_REQUIRE(!blocked);
    BOOST_CHECK(blocked.error().code == ErrorCode::UserUploadRecordLimit);
    auto snapshot = f.run<UploadCapacityView>(GetMyUploadCapacity{});
    BOOST_REQUIRE(snapshot);
    BOOST_CHECK_EQUAL(snapshot.value().activeCount, 0U);
    BOOST_CHECK_EQUAL(snapshot.value().recordCount, 1U);
    fault.armed = true;
    auto unknown = create(reduced, '3');
    BOOST_REQUIRE(!unknown);
    BOOST_CHECK(unknown.error().code == ErrorCode::CommitOutcomeUnknown);
    BOOST_CHECK_EQUAL(fault.calls.load(), 1U);
    snapshot = f.run<UploadCapacityView>(GetMyUploadCapacity{});
    BOOST_REQUIRE(snapshot);
    BOOST_CHECK_EQUAL(snapshot.value().recordCount, 0U);
    auto fresh = r.reopenTransfer();
    BOOST_REQUIRE(fresh);
    UploadService reconciled(*fresh.value(), clock, *r.transferIds, *r.nodeIds, *r.contentIds, {}, options);
    auto admitted = create(reconciled, '3');
    BOOST_REQUIRE(admitted && admitted.value().inserted);
    BOOST_CHECK(admitted.value().upload.expiresAt == clock.time + std::chrono::hours(24));
}

// 每页一条时能越过正常记录并在禁用后绕回扫描。
BOOST_AUTO_TEST_CASE(one_row_sweeps_pass_healthy_first_page_and_wrap_after_disable) {
    UploadSettings options;
    options.scanBatch = PageSize::from(1).value();
    options.capacity.activeUser = UserActiveLimit::from(5).value();
    Fixture f({}, true, nullptr, {}, options);
    const auto admin = f.context;
    auto first = f.run<UploadCreated>(f.command());
    BOOST_REQUIRE(first);
    auto resources = makeInstanceMetadataResources(f.root / ".anof/metadata.sqlite3");
    BOOST_REQUIRE(resources);
    auto& r = resources.value();
    auto member = enterNewMember(f, r, "sweep_user", "fixture-password-only", AuthenticationSource::ipv4({ 127, 0, 0, 5 }));
    for (char i : std::string("123")) {
        auto cmd = f.command();
        auto key = cmd.clientUploadId.toString();
        key.back() = i;
        cmd.clientUploadId = OperationId::parse(key).value();
        BOOST_REQUIRE(f.run<UploadCreated>(cmd));
    }
    auto snap = f.run<UploadCapacityView>(GetMyUploadCapacity{});
    BOOST_REQUIRE(snap);
    BOOST_CHECK_EQUAL(snap.value().recordCount, 3U);
    BOOST_CHECK_EQUAL(snap.value().limits.activeUser.value(), 5);
    auto forbidden = f.run<DownloadConcurrencyView>(GetDownloadConcurrency{ member.id });
    BOOST_REQUIRE(!forbidden);
    BOOST_CHECK(forbidden.error().code == ErrorCode::Forbidden);
    auto sweep = [&] {
        f.uploads.notifyUserDisabled(member.id);
        BOOST_REQUIRE(test::waitFor(f.loop, [&] {
            return !f.metadata.snapshot().outstanding && !f.disk.snapshot().outstanding;
        }));
    };
    sweep();
    f.context = admin;
    AccountService accounts(*r.metadata, *r.clock);
    BOOST_REQUIRE(accounts.execute(*admin, SetUserEnabledCommand{ member.id, UserCondition{ member.id, member.revision }, false }));
    for (int i = 0; i < 6; ++i) sweep();
    auto storage = f.run<StorageView>(GetStorageCommand{});
    BOOST_REQUIRE(storage);
    BOOST_CHECK_EQUAL(storage.value().accounting.reserved.value(), 3);
    auto remaining = f.run<UploadView>(GetUploadCommand{ first.value().upload.id });
    BOOST_REQUIRE(remaining);
    BOOST_CHECK(remaining.value().state == UploadState::Open);
}

// 降低上限后恢复仍保留多页已有上传。
BOOST_AUTO_TEST_CASE(recovery_with_lower_limits_preserves_existing_uploads_across_pages) {
    UploadSettings reduced;
    reduced.capacity.activeUser = UserActiveLimit::from(1).value();
    reduced.capacity.recordsInstance = UploadRecordLimit::from(1).value();
    reduced.scanBatch = PageSize::from(1).value();
    reduced.time.idle = UploadDays::from(1).value();
    std::vector<Upload> seeded;
    Fixture f([&](Fixture& seed) {
        auto resources = makeInstanceMetadataResources(seed.root / ".anof/metadata.sqlite3");
        BOOST_REQUIRE(resources);
        auto& r = resources.value();
        UploadService service(dynamic_cast<TransferMetadataStore&>(*r.metadata), *r.clock, *r.transferIds, *r.nodeIds, *r.contentIds);
        for (char i : std::string("123")) {
            auto cmd = seed.command();
            auto key = cmd.clientUploadId.toString();
            key.back() = i;
            cmd.clientUploadId = OperationId::parse(key).value();
            auto result = service.create(*seed.context, cmd, ByteCount::from(1048576).value(), {});
            BOOST_REQUIRE(result);
            seeded.push_back(result.value().upload);
        }
    },
              true, nullptr, {}, reduced);
    auto snapshot = f.run<UploadCapacityView>(GetMyUploadCapacity{});
    BOOST_REQUIRE(snapshot);
    BOOST_CHECK_EQUAL(snapshot.value().activeCount, 3U);
    BOOST_CHECK_EQUAL(snapshot.value().limits.activeUser.value(), 1);
    auto blocked = f.run<UploadCreated>(f.command());
    BOOST_REQUIRE(!blocked);
    BOOST_CHECK(blocked.error().code == ErrorCode::UserActiveUploadLimit);
    for (const auto& row : seeded) {
        auto replay = f.command();
        replay.clientUploadId = row.clientUploadId;
        auto current = f.run<UploadCreated>(replay);
        BOOST_REQUIRE(current);
        BOOST_CHECK(current.value().upload.id == row.id);
        BOOST_CHECK(current.value().upload.state == UploadState::Open);
        BOOST_CHECK(current.value().upload.expiresAt == row.expiresAt);
        BOOST_REQUIRE(f.run<void>(CancelUploadCommand{ row.id }));
    }
    blocked = f.run<UploadCreated>(f.command());
    BOOST_REQUIRE(!blocked);
    BOOST_CHECK(blocked.error().code == ErrorCode::InstanceUploadRecordLimit);
}

// 磁盘队列满时重试清理并继续处理余项。
BOOST_AUTO_TEST_CASE(cleanup_window_retries_full_disk_queue_and_revisits_remaining_rows) {
    UploadSettings options;
    options.scanBatch = PageSize::from(2).value();
    Fixture f({}, true, nullptr, {}, options);
    std::vector<UploadId> ids;
    for (char digit : std::string("123456789a")) {
        auto cmd = f.command();
        auto key = cmd.clientUploadId.toString();
        key.back() = digit;
        cmd.clientUploadId = OperationId::parse(key).value();
        auto created = f.run<UploadCreated>(cmd);
        BOOST_REQUIRE(created);
        ids.push_back(created.value().upload.id);
    }
    auto view = f.run<UploadConcurrencyView>(GetUploadConcurrency{});
    BOOST_REQUIRE(view);
    std::promise<void> release;
    auto gate = release.get_future().share();
    auto job = f.disk.submit([gate](auto&) -> Result<void> { gate.wait(); return {}; }, [](auto) {});
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(job));
    BOOST_REQUIRE(test::waitFor(f.loop, [&] { return f.disk.snapshot().running == 1; }));
    for (unsigned i = 0; i < 8; ++i) {
        auto queued = f.disk.submit([](auto&) -> Result<void> { return {}; }, [](auto) {}, true);
        BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(queued));
    }
    for (auto id : ids) BOOST_REQUIRE(f.run<void>(CancelUploadCommand{ id }));
    auto capacity = f.run<UploadCapacityView>(GetMyUploadCapacity{});
    BOOST_REQUIRE(capacity);
    BOOST_CHECK_EQUAL(capacity.value().activeCount, 0U);
    BOOST_CHECK_EQUAL(capacity.value().recordCount, ids.size());
    release.set_value();
    auto resources = makeInstanceMetadataResources(f.root / ".anof/metadata.sqlite3");
    BOOST_REQUIRE(resources);
    auto& r = resources.value();
    UploadService service(dynamic_cast<TransferMetadataStore&>(*r.metadata), *r.clock, *r.transferIds, *r.nodeIds, *r.contentIds);
    auto reserved = [&] {
        auto storage = service.storage(*f.context);
        return storage ? storage.value().accounting.reserved.value() : -1;
    };
    BOOST_REQUIRE(test::waitFor(f.loop, [&] { return reserved() == 6; }));
    f.uploads.notifyUserDisabled(view.value().tag.user, false);
    BOOST_REQUIRE(test::waitFor(f.loop, [&] { return reserved() == 0; }));
}

// 冻结的上传不能阻塞后续页清理。
BOOST_AUTO_TEST_CASE(frozen_upload_does_not_block_later_cleanup_pages) {
    UploadSettings settings;
    settings.scanBatch = PageSize::from(1).value();
    Fixture f({}, true, nullptr, {}, settings);
    auto first = f.run<UploadCreated>(f.command());
    BOOST_REQUIRE(first);
    const auto id = first.value().upload.id;
    auto open = [&] { return f.run<PatchPreparation>(PreparePatchCommand{ id, {}, ByteCount::from(3).value() }); };
    auto patch = open();
    BOOST_REQUIRE(patch);
    bool armed = false;
    auto inject = f.metadata.submitOperation([](auto& r) -> Result<void> {
        r.reopenTransfer = [reopen = r.reopenTransfer, fail = true]() mutable -> Result<std::unique_ptr<TransferMetadataStore>> {
            if (std::exchange(fail, false)) return ErrorCode::Retryable;
            return reopen();
        };
        return {}; }, [&](auto) { armed = true; });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(inject));
    BOOST_REQUIRE(test::waitFor(f.loop, [&] { return armed; }));
    std::get<PreparedPatch>(patch.value()).stream->cancel();
    auto idle = [&] { return !f.metadata.snapshot().outstanding && !f.disk.snapshot().outstanding; };
    BOOST_REQUIRE(test::waitFor(f.loop, idle));
    auto frozen = open();
    BOOST_REQUIRE(!frozen);
    BOOST_CHECK(frozen.error().code == ErrorCode::Retryable);
    BOOST_REQUIRE(f.run<void>(CancelUploadCommand{ id }));

    auto cmd = f.command();
    cmd.clientUploadId = OperationId::parse("23456789-1234-4234-8234-123456789abd").value();
    auto later = f.run<UploadCreated>(cmd);
    BOOST_REQUIRE(later);
    auto resources = makeInstanceMetadataResources(f.root / ".anof/metadata.sqlite3");
    BOOST_REQUIRE(resources);
    auto& r = resources.value();
    UploadService service(dynamic_cast<TransferMetadataStore&>(*r.metadata), *r.clock, *r.transferIds, *r.nodeIds, *r.contentIds);
    auto pending = service.cancel(*f.context, later.value().upload.id);
    BOOST_REQUIRE(pending);
    for (int i = 0; i < 3; ++i) {
        f.uploads.notifyUserDisabled(pending.value().userId, false);
        BOOST_REQUIRE(test::waitFor(f.loop, idle));
    }
    auto held = service.read(id), cleaned = service.read(later.value().upload.id);
    BOOST_REQUIRE(held && cleaned);
    BOOST_CHECK(held.value().cleanupPending);
    BOOST_CHECK(!cleaned.value().cleanupPending);
    BOOST_CHECK(std::filesystem::exists(f.root / ".anof/uploads" / (id.toString() + ".part")));
}

// 暂停记录占满前页也不能饿死过期和校验工作。
BOOST_AUTO_TEST_CASE(paused_pages_do_not_starve_expiry_or_verification) {
    UploadSettings options;
    options.scanBatch = PageSize::from(1).value();
    Fixture f({}, true, nullptr, {}, options);
    auto idle = [&] { return !f.metadata.snapshot().outstanding && !f.disk.snapshot().outstanding; };
    BOOST_REQUIRE(test::waitFor(f.loop, idle));
    auto create = [&](char suffix, std::int64_t size) {
        auto cmd = f.command(size);
        auto key = cmd.clientUploadId.toString();
        key.back() = suffix;
        cmd.clientUploadId = OperationId::parse(key).value();
        auto row = f.run<UploadCreated>(cmd);
        BOOST_REQUIRE(row);
        return row.value().upload.id;
    };
    auto first = create('1', 3);
    auto second = create('2', 3);
    auto resources = makeInstanceMetadataResources(f.root / ".anof/metadata.sqlite3");
    BOOST_REQUIRE(resources);
    auto& r = resources.value();
    options.time.idle = UploadDays::from(1).value();
    UploadService service(dynamic_cast<TransferMetadataStore&>(*r.metadata), *r.clock, *r.transferIds, *r.nodeIds, *r.contentIds,
                          {}, options);
    auto third = service.create(*f.context, f.command(), ByteCount::from(1048576).value(), {});
    BOOST_REQUIRE(third);
    const auto& expiring = third.value().upload;
    {
        auto store = anof::testing::faultFixtureFiles(f.root);
        auto& files = *std::get<std::unique_ptr<TransferFileStore>>(store);
        auto handle = files.create(expiring.id);
        BOOST_REQUIRE(std::holds_alternative<OwnedTransferFile>(handle));
        BOOST_REQUIRE(service.opened(expiring.id, expiring.generation));
    }
    auto last = create('4', 0);
    BOOST_REQUIRE(service.acceptComplete(*f.context, { last, {} }));
    struct Later final : Clock {
        UtcTime time;
        UtcTime now() const override { return time; }
    };
    bool changed = false;
    auto advance = f.metadata.submitOperation([](auto& worker) -> Result<void> {
        auto clock = std::make_unique<Later>();
        clock->time = worker.clock->now() + std::chrono::hours(48);
        worker.clock = std::move(clock);
        return {}; }, [&](auto) { changed = true; });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(advance));
    BOOST_REQUIRE(test::waitFor(f.loop, [&] { return changed; }));
    for (int i = 0; i < 6; ++i) {
        f.uploads.notifyUserDisabled(expiring.userId, false);
        BOOST_REQUIRE(test::waitFor(f.loop, idle));
    }
    for (auto id : { first, second }) {
        auto row = service.read(id);
        BOOST_REQUIRE(row && row.value().state == UploadState::Open);
    }
    auto expired = service.read(expiring.id);
    BOOST_REQUIRE(expired && expired.value().state == UploadState::Expired && !expired.value().cleanupPending);
    auto published = service.read(last);
    BOOST_REQUIRE(published && published.value().state == UploadState::Completed);
    auto storage = f.run<StorageView>(GetStorageCommand{});
    BOOST_REQUIRE(storage);
    BOOST_CHECK_EQUAL(storage.value().accounting.reserved.value(), 6);
}

namespace {
NodeId occupyTarget(Fixture& f) {
    auto resources = makeInstanceMetadataResources(f.root / ".anof/metadata.sqlite3");
    BOOST_REQUIRE(resources);
    auto& r = resources.value();
    CreateDirectory create(*r.metadata, *r.clock, *r.nodeIds);
    auto result = create.execute(*f.context, { f.space->id, f.space->rootNodeId, "payload" });
    BOOST_REQUIRE(result);
    return result.value().directory.id;
}

CreateUploadCommand anotherKey(CreateUploadCommand cmd) {
    cmd.clientUploadId = OperationId::parse("23456789-1234-4234-8234-123456789abd").value();
    return cmd;
}

UploadView waitForPublication(Fixture& f, UploadId id, UploadState state) {
    for (unsigned i = 0; i < 100; ++i) {
        auto view = f.run<UploadView>(GetUploadCommand{ id });
        BOOST_REQUIRE(view);
        if (view.value().state == state && (state != UploadState::Ready || view.value().lastError)) return view.value();
    }
    BOOST_FAIL("missing publication result");
    return f.run<UploadView>(GetUploadCommand{ id }).value();
}
}  // namespace

// 目标已占用时在分配标识、访问磁盘和检查容量前拒绝登记。
BOOST_AUTO_TEST_CASE(registration_rejects_occupied_directory_before_id_disk_and_capacity_checks) {
    UploadSettings options;
    options.capacity.activeUser = UserActiveLimit::from(1).value();
    Fixture f({}, true, nullptr, {}, options);
    auto folder = occupyTarget(f);
    auto cmd = f.command();
    auto rejected = f.run<UploadCreated>(cmd);
    BOOST_REQUIRE(!rejected);
    BOOST_CHECK(rejected.error().code == ErrorCode::NameConflict);
    BOOST_CHECK(std::filesystem::is_empty(f.root / ".anof/uploads"));
    auto counts = f.run<UploadCapacityView>(GetMyUploadCapacity{});
    BOOST_REQUIRE(counts);
    BOOST_CHECK_EQUAL(counts.value().activeCount, 0U);
    BOOST_CHECK_EQUAL(counts.value().recordCount, 0U);
    BOOST_CHECK_EQUAL(f.run<StorageView>(GetStorageCommand{}).value().accounting.reserved.value(), 0);
    auto resources = makeInstanceMetadataResources(f.root / ".anof/metadata.sqlite3");
    BOOST_REQUIRE(resources);
    auto& r = resources.value();
    struct RejectIds : TransferIdGenerator {
        Result<UploadId> uploadId() override { return ErrorCode::InternalError; }
        Result<BlobId> blobId() override { return ErrorCode::InternalError; }
    } ids;
    UploadService service(dynamic_cast<TransferMetadataStore&>(*r.metadata), *r.clock, ids, *r.nodeIds, *r.contentIds);
    auto noDisk = service.create(*f.context, cmd, ByteCount{}, ByteCount{});
    BOOST_REQUIRE(!noDisk);
    BOOST_CHECK(noDisk.error().code == ErrorCode::NameConflict);

    auto moved = cmd;
    moved.parameters.target.parentId = folder;
    auto created = f.run<UploadCreated>(moved);
    BOOST_REQUIRE(created);
    auto changed = f.run<UploadCreated>(cmd);
    BOOST_REQUIRE(!changed);
    BOOST_CHECK(changed.error().code == ErrorCode::UploadKeyConflict);
    auto full = f.run<UploadCreated>(anotherKey(cmd));
    BOOST_REQUIRE(!full);
    BOOST_CHECK(full.error().code == ErrorCode::NameConflict);
    BOOST_CHECK_EQUAL(f.run<UploadCapacityView>(GetMyUploadCapacity{}).value().recordCount, 1U);
    BOOST_CHECK_EQUAL(f.run<StorageView>(GetStorageCommand{}).value().accounting.reserved.value(), 3);

    enterNewMember(f, r, "outsider", "fixture-password-only", AuthenticationSource::ipv4({ 127, 0, 0, 4 }));
    auto hidden = f.run<UploadCreated>(cmd);
    BOOST_REQUIRE(!hidden);
    BOOST_CHECK(hidden.error().code == ErrorCode::NotFound);
}

// 同名登记不占名，发布完成后拒绝新键再次登记。
BOOST_AUTO_TEST_CASE(same_name_registrations_do_not_reserve_the_name_and_published_file_blocks_new_keys) {
    Fixture f;
    auto cmd = f.command(0);
    auto first = f.run<UploadCreated>(cmd);
    auto second = f.run<UploadCreated>(anotherKey(cmd));
    BOOST_REQUIRE(first && second);
    auto a = first.value().upload.id;
    auto b = second.value().upload.id;
    BOOST_REQUIRE(a != b);
    BOOST_REQUIRE(f.run<UploadCompletionAccepted>(CompleteUploadCommand{ a, {} }));
    auto winner = waitForPublication(f, a, UploadState::Completed);
    BOOST_REQUIRE(winner.resultNodeId);
    auto fresh = cmd;
    fresh.clientUploadId = OperationId::parse("23456789-1234-4234-8234-123456789abe").value();
    auto conflict = f.run<UploadCreated>(fresh);
    BOOST_REQUIRE(!conflict);
    BOOST_CHECK(conflict.error().code == ErrorCode::NameConflict);
    auto replay = f.run<UploadCreated>(cmd);
    BOOST_REQUIRE(replay);
    BOOST_CHECK(replay.value().upload.id == a);
    BOOST_REQUIRE(f.run<UploadCompletionAccepted>(CompleteUploadCommand{ b, {} }));
    auto ready = waitForPublication(f, b, UploadState::Ready);
    BOOST_CHECK(ready.lastError == TransferFailure::NameConflict);
    BOOST_REQUIRE(f.run<UploadCompletionAccepted>(CompleteUploadCommand{ b, UploadTarget{ f.space->rootNodeId, "next" } }));
    auto other = waitForPublication(f, b, UploadState::Completed);
    BOOST_CHECK(other.resultNodeId && other.resultNodeId != winner.resultNodeId);
    auto retried = f.run<UploadCreated>(anotherKey(cmd));
    BOOST_REQUIRE(retried);
    BOOST_CHECK(retried.value().upload.id == b);
    BOOST_CHECK_EQUAL(retried.value().upload.target.name, "next");
    BOOST_CHECK(retried.value().upload.presentation.originalTarget == cmd.parameters.target);
}

// 发布意图已写入后发生重名，保留已移动内容供改换目标或取消。
BOOST_AUTO_TEST_CASE(occupied_after_publication_intent_keeps_moved_bytes_for_retarget_or_cancel) {
    for (bool cancel : { false, true }) {
        std::optional<Upload> seeded;
        std::optional<NodeId> directory;
        Fixture f([&](Fixture& fixture) {
            seeded = seedUpload(fixture, UploadState::Committing, true);
            directory = occupyTarget(fixture);
        });
        auto ready = waitForPublication(f, seeded->id, UploadState::Ready);
        BOOST_CHECK(ready.lastError == TransferFailure::NameConflict);
        BOOST_CHECK_EQUAL(ready.offset.value(), 3);
        BOOST_CHECK(ready.actualSha256 == seeded->actualSha256);
        auto before = f.run<StorageView>(GetStorageCommand{});
        BOOST_REQUIRE(before);
        BOOST_CHECK_EQUAL(before.value().accounting.reserved.value(), 3);
        BOOST_CHECK_EQUAL(before.value().accounting.retained.value(), 0);
        if (cancel) {
            BOOST_REQUIRE(f.run<void>(CancelUploadCommand{ seeded->id }));
        } else {
            BOOST_REQUIRE(f.run<UploadCompletionAccepted>(CompleteUploadCommand{ seeded->id, UploadTarget{ *directory, "recovered" } }));
            auto completed = waitForPublication(f, seeded->id, UploadState::Completed);
            BOOST_CHECK(completed.actualSha256 == seeded->actualSha256);
            BOOST_CHECK(completed.target.parentId == *directory);
        }
        bool released = false;
        for (unsigned i = 0; i < 100 && !released; ++i) {
            auto storage = f.run<StorageView>(GetStorageCommand{});
            BOOST_REQUIRE(storage);
            released = storage.value().accounting.reserved.value() == 0;
            if (released) BOOST_CHECK_EQUAL(storage.value().accounting.retained.value(), cancel ? 0 : 3);
        }
        BOOST_REQUIRE(released);
        auto resources = makeInstanceMetadataResources(f.root / ".anof/metadata.sqlite3");
        BOOST_REQUIRE(resources);
        auto snapshot = resources.value().metadata->beginRead();
        BOOST_REQUIRE(snapshot);
        auto original = snapshot.value()->nodes().find(*directory);
        BOOST_REQUIRE(original && original.value());
        BOOST_CHECK(std::holds_alternative<DirectoryContent>(original.value()->content));
        BOOST_CHECK_EQUAL(original.value()->metadata.name, "payload");
    }
}
