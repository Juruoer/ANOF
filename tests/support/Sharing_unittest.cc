// 检查分享期限、恢复历史、名额和异步端口的边界。
#define BOOST_TEST_MODULE AnofSharing
#include <anof/application/maintenance/PrepareInstance.h>
#include <anof/application/ports/HistoryDeletion.h>
#include <anof/application/ports/HistoryDeletionDispatcher.h>
#include <anof/application/ports/OverviewDispatcher.h>
#include <anof/application/ports/ShareMaintenance.h>
#include <anof/application/sharing/ShareSaveBudget.h>
#include <anof/domain/transfer/PreviewProbe.h>
#include <tests/support/ShareDispatcherFixture.h>
#include <tests/support/SharingFixture.h>

#include <boost/test/unit_test.hpp>
using namespace anof;
using namespace anof::testing;
using namespace std::chrono;

// 默认值、组合约束和绝对时间溢出必须在持久化前被发现。
BOOST_AUTO_TEST_CASE(expiration_bounds) {
    InstanceConfiguration config;
    config.developmentHttp = true;
    auto& s = config.sharing;
    UtcTime now{};
    BOOST_CHECK(validateInstanceConfiguration(config));
    BOOST_CHECK(shareExpiry(now, {}, s).value() == now + hours(168));
    BOOST_CHECK(!shareExpiry(now, ShareDays::from(366).value(), s));
    BOOST_CHECK(!shareExpiry(UtcTime::max(), {}, s));
    BOOST_CHECK(!ShareDays::from(0));
    BOOST_CHECK(!AnonymousDownloadRate::from(0));
    s.maxExpirationDays = ShareDays::from(6).value();
    BOOST_CHECK(!validateInstanceConfiguration(config));
}

// 到期即终止短期资格，延迟撤销不能重置保留期。
BOOST_AUTO_TEST_CASE(expiry_and_retention) {
    SharingClock clock;
    auto row = clock.sample();
    clock.current = row.expiresAt - seconds(1);
    BOOST_CHECK(visitExpiry(row, clock.now(), VisitMinutes{}).value() == row.expiresAt);
    BOOST_CHECK(!row.forgetAfter(clock.now(), ShareDays{}).value());
    clock.current += seconds(1);
    BOOST_CHECK(!visitExpiry(row, clock.now(), VisitMinutes{}));
    row.invalidation = row.invalidate(ShareState::Revoked, clock.now() + hours(1)).value();
    BOOST_CHECK(row.state(row.createdAt) == ShareState::Expired);
    BOOST_CHECK(row.forgetAfter(clock.now(), SharingSettings{}.shareHistoryRetentionDays).value() == row.expiresAt + hours(720));
}

// 已撤销、备份后到期和原活动记录都不能在恢复或回拨后重新授权。
BOOST_AUTO_TEST_CASE(restore_preserves_history_only) {
    auto row = SharingClock{}.sample();
    ShareEvidence history{ ShareOrigin::RestoredHistory, false, false, false };
    BOOST_CHECK(!history.validFor(row));
    auto restored = restoreShareHistory(row, row.createdAt, row.createdAt + hours(1)).value();
    BOOST_CHECK(history.validFor(restored));
    BOOST_CHECK(restored.state(row.createdAt) == ShareState::Restored);
    BOOST_CHECK(!visitExpiry(restored, row.createdAt, VisitMinutes{}));
    BOOST_CHECK(restoreShareHistory(row, row.expiresAt, row.createdAt).value().invalidation->reason == ShareState::Expired);
    BOOST_CHECK(restoreShareHistory(row, row.createdAt, row.expiresAt).value().invalidation->reason == ShareState::Expired);
    row.invalidation = row.invalidate(ShareState::Revoked, row.createdAt).value();
    BOOST_CHECK(restoreShareHistory(row, row.createdAt, row.expiresAt).value().invalidation->at == row.createdAt);
    row.passwordProtected = true;
    ShareEvidence original{ ShareOrigin::Original, true, true, false };
    BOOST_CHECK(!original.validFor(row));
    row.linkAvailable = false;
    BOOST_CHECK(history.validFor(row));
    history.hasDigest = true;
    BOOST_CHECK(!history.validFor(row));
    row.invalidation->reason = ShareState::Active;
    BOOST_CHECK(!row.validLifecycle());
    BOOST_CHECK(!restoreShareHistory(row, row.createdAt, row.createdAt));
}

// 验证凭据用途隔离和批次输入去重。
BOOST_AUTO_TEST_CASE(credentials_and_batch) {
    static_assert(!std::is_copy_constructible_v<ShareToken>);
    static_assert(!std::is_convertible_v<VisitToken, ShareToken>);
    BOOST_CHECK(ShareToken::parse(std::string(43, 'A')));
    BOOST_CHECK(!VisitToken::parse(std::string(42, 'A') + "B"));
    ShareTarget target{ sharingId<ShareId>('2') };
    BOOST_CHECK(!BatchItems<ShareTarget>::from({ target, target }));
}

// 分别打满两个名额池，匿名流只占总下载中的一部分。
BOOST_AUTO_TEST_CASE(admission_and_sampling) {
    SharingSettings settings;
    ShareCounts counts{};
    BOOST_CHECK(!counts.full(settings));
    counts.total = ShareCount::from(10000).value();
    BOOST_CHECK(counts.full(settings));
    counts = { ShareCount::from(1000).value(), ShareCount::from(1000).value() };
    BOOST_CHECK(counts.full(settings));
    RuntimeUsage usage{ 1, 2, 2, {} };
    BOOST_CHECK(usage.valid());
    usage.anonymousDownloads = 3;
    BOOST_CHECK(!usage.valid());
}

// 即使接入方已释放句柄，取消或启动后丧失权限都必须收到一次最终通知。
BOOST_AUTO_TEST_CASE(cancellation_and_late_denial) {
    for (bool cancel : { true, false }) {
        PendingCompletion<void> task;
        int calls = 0;
        auto accepted = task.accept([&](TaskCompletion<void> completion) {
            ++calls;
            if (cancel)
                BOOST_CHECK(std::holds_alternative<CancelledBeforeStart>(completion.outcome));
            else
                BOOST_CHECK(std::get<Result<void>>(completion.outcome).error().code == ErrorCode::NotFound);
        });
        auto& handle = std::get<AcceptedTask>(accepted).handle;
        if (!cancel) BOOST_REQUIRE(task.start());
        BOOST_CHECK(handle->cancelBeforeStart() == (cancel ? CancelBeforeStartResult::Cancelled : CancelBeforeStartResult::AlreadyRunning));
        handle.reset();
        BOOST_CHECK(!task.start());
        BOOST_CHECK_EQUAL(calls, 0);
        BOOST_CHECK(task.finish(ErrorCode::NotFound));
        BOOST_CHECK(!task.finish(ErrorCode::NotFound));
        BOOST_CHECK_EQUAL(calls, 1);
    }
}

// 已删除上传只在原期限届满且清理责任解除后才能忘记原键。
BOOST_AUTO_TEST_CASE(deletion_evidence_survives_clock_rollback) {
    auto now = SharingClock{}.now();
    UploadTarget target{ sharingId<NodeId>('1'), "sample" };
    Upload upload{ sharingId<UploadId>('2'), sharingId<UserId>('3'), sharingId<OperationId>('4'), { sharingId<SpaceId>('5'), target, {}, {} }, target, {}, UploadState::Creating, {}, {}, {}, StagingLocation::Temporary, {}, now, now, {}, {}, {} };
    BOOST_CHECK(UploadDeletion::from(upload, now).error().code == ErrorCode::UploadStateConflict);
    upload.state = UploadState::Cancelled;
    BOOST_CHECK(UploadDeletion::from(upload, now).error().code == ErrorCode::IntegrityError);
    upload.terminalAt = now;
    upload.forgetAfter = now + hours(24);
    auto proof = UploadDeletion::from(upload, now - seconds(1)).value();
    BOOST_CHECK(proof.deletedAt == now);
    BOOST_CHECK(proof.forgetAfter == *upload.forgetAfter);
    BOOST_CHECK(!proof.mayPrune(proof.forgetAfter - microseconds(1), false));
    BOOST_CHECK(!proof.mayPrune(proof.forgetAfter, true));
    BOOST_CHECK(proof.mayPrune(proof.forgetAfter, false));
}

// 协议夹具可分别模拟密码错误、成功的概况以及无处理器的同步拒绝。
BOOST_AUTO_TEST_CASE(share_and_overview_dispatcher_fixtures) {
    ShareDispatcherFixture shares;
    ShareActionDispatcherFixture actions;
    PendingCompletion<ShareExchange> exchange;
    actions.exchange = [&](VisitorContext, OpenShare, Completion<ShareExchange> done) { return exchange.accept(std::move(done)); };
    bool notified = false;
    auto link = SharingClock{}.sample();
    auto submit = actions.submit(VisitorContext{ sharingId<RequestId>('1'), {} },
                                 OpenShare{ link.id, ShareToken::parse(std::string(43, 'A')).value(), VisitMode::Token, {}, AuthenticationSource::ipv4({ 1, 2, 3, 4 }) },
                                 [&](TaskCompletion<ShareExchange> c) { notified = std::get<Result<ShareExchange>>(c.outcome).error().code == ErrorCode::SharePasswordInvalid; });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(submit));
    BOOST_REQUIRE(exchange.start() && exchange.finish(ErrorCode::SharePasswordInvalid) && notified);
    shares.downloadStarted(link.id);
    BOOST_REQUIRE(shares.downloads.size() == 1 && shares.downloads.front() == link.id);
    auto value = OverviewDispatcherFixture::sample();
    BOOST_CHECK(value.runtime.valid() && !value.storage.disk);
    HistoryDeletionDispatcherFixture deletion;
    auto request = RequestContext{ { SessionDigest{ SessionDigest::Bytes{} }, CredentialMode::Bearer }, sharingId<RequestId>('1') };
    auto rejected = deletion.submit(request, DeleteInviteCommand{ sharingId<InviteId>('3') }, [](auto) { BOOST_FAIL("unexpected completion"); });
    BOOST_CHECK(std::get<SubmitError>(rejected) == SubmitError::QueueFull);
}

// 仅取首码点，包括四字节字符。首字符不可见时不继续寻找后面的可见姓名。
BOOST_AUTO_TEST_CASE(masked_sharer_initial) {
    auto mask = [](const char* text) { return MaskedSharerName(DisplayName::parse(text).value()).value(); };
    BOOST_CHECK_EQUAL(mask("X"), "X***");
    BOOST_CHECK_EQUAL(mask("A******"), "A***");
    BOOST_CHECK_EQUAL(mask("测试"), "测***");
    BOOST_CHECK_EQUAL(mask("éclair"), "é***");
    BOOST_CHECK_EQUAL(mask("e\u0301"), "e***");
    BOOST_CHECK_EQUAL(mask("🐱家"), "🐱***");
    for (auto text : { "*姓名", " A", "\u200dA", "\u0301A", "\u2800A", "\u3164A", "\ue000A" })
        BOOST_CHECK_EQUAL(mask(text), "****");
}

// 请求数和展开节点数分别计量，失败项不能消耗剩余预算。
BOOST_AUTO_TEST_CASE(save_share_limits) {
    using Targets = BatchItems<SharedNodeTarget>;
    BOOST_CHECK(!Targets::from({}));
    BOOST_CHECK(Targets::from(sharedTargets(100)));
    BOOST_CHECK(!Targets::from(sharedTargets(101)));
    auto repeated = sharedTargets(2);
    repeated[1] = repeated[0];
    BOOST_CHECK(!Targets::from(repeated));
    BOOST_CHECK(summarizeTree(sharedTree(1000)));
    BOOST_CHECK(summarizeTree(sharedTree(1001)).error().code == ErrorCode::TreeLimitExceeded);
    QueryBudget query;
    for (auto limit : { 0U, 1U, 1000U, 1001U }) {
        query.activeTreeLimit = limit;
        BOOST_CHECK(validateQueryBudget(query).hasValue() == (limit == 1 || limit == 1000));
    }
    ShareSaveBudget budget;
    BOOST_CHECK(!budget.charge(0));
    BOOST_REQUIRE(budget.charge(600));
    BOOST_CHECK(budget.charge(401).error().code == ErrorCode::TreeLimitExceeded);
    BOOST_CHECK_EQUAL(budget.remaining(), 400U);
    BOOST_REQUIRE(budget.charge(400));
    BOOST_CHECK(!budget.charge(1));
    BOOST_CHECK_EQUAL(budget.remaining(), 0U);
}

// 需要密码时只传来源提示。保存结果按源 ID 关联，未知提交与后续未执行项分开。
BOOST_AUTO_TEST_CASE(share_exchange_and_save_results) {
    ShareActionDispatcherFixture actions;
    PendingCompletion<ShareExchange> exchange;
    actions.exchange = [&](VisitorContext, OpenShare, Completion<ShareExchange> done) {
        return exchange.accept(std::move(done));
    };
    auto link = SharingClock{}.sample();
    auto request = sharingId<RequestId>('1');
    bool challenged = false;
    auto opened = actions.submit(VisitorContext{ request, {} },
                                 OpenShare{ link.id, ShareToken::parse(std::string(43, 'A')).value(), VisitMode::Token, {}, AuthenticationSource::ipv4({ 1, 2, 3, 4 }) },
                                 [&](TaskCompletion<ShareExchange> c) {
                                     auto& result = std::get<Result<ShareExchange>>(c.outcome).value();
                                     challenged = std::get<SharePasswordChallenge>(result).sharerMaskedName.value() == "陈***";
                                 });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(opened));
    BOOST_REQUIRE(exchange.start());
    BOOST_REQUIRE(exchange.finish(ShareExchange{ SharePasswordChallenge{ MaskedSharerName(DisplayName::parse("陈").value()) } }));
    BOOST_CHECK(challenged);

    PendingCompletion<SaveSharedNodesReply> save;
    actions.save = [&](RequestContext, SaveSharedNodes cmd, Completion<SaveSharedNodesReply> done) {
        BOOST_CHECK(cmd.access.id == link.id && cmd.targets.items().size() == 4);
        return save.accept(std::move(done));
    };
    SaveSharedNodesReply reply;
    auto accepted = actions.submit(RequestContext{ { SessionDigest{ SessionDigest::Bytes{} }, CredentialMode::Bearer }, request },
                                   SaveSharedNodes{ { link.id, VisitToken::parse(std::string(43, 'A')).value() },
                                                    sharedNodeId(5),
                                                    BatchItems<SharedNodeTarget>::from(sharedTargets(4)).value(),
                                                    {} },
                                   [&](TaskCompletion<SaveSharedNodesReply> c) {
                                       reply = std::get<Result<SaveSharedNodesReply>>(c.outcome).value();
                                   });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(accepted));
    BOOST_REQUIRE(save.start());
    BOOST_REQUIRE(save.finish(SaveSharedNodesReply{
        { sharedNodeId(0), sharedNodeId(6) },
        { sharedNodeId(1), BatchRejected{ ErrorCode::NameConflict } },
        { sharedNodeId(2), BatchCommitUnknown{} },
        { sharedNodeId(3), BatchUnexecuted{ BatchStop::CommitUnknown } } }));
    BOOST_REQUIRE_EQUAL(reply.size(), 4U);
    for (std::size_t i = 0; i < reply.size(); ++i) BOOST_CHECK(reply[i].id == sharedNodeId(i));
    BOOST_CHECK(std::get<NodeId>(reply[0].outcome) == sharedNodeId(6));
    BOOST_CHECK(std::get<BatchRejected>(reply[1].outcome).code == ErrorCode::NameConflict);
    BOOST_CHECK(std::holds_alternative<BatchCommitUnknown>(reply[2].outcome));
    BOOST_CHECK(std::get<BatchUnexecuted>(reply[3].outcome).reason == BatchStop::CommitUnknown);
}

// HEAD 和 GET 都可请求预览。探测窗口不能替代文件总长度，也不能把不支持的内容变成附件。
BOOST_AUTO_TEST_CASE(preview_dispatch_metadata) {
    BOOST_CHECK_EQUAL(kPreviewProbeBytes, 32768U);
    for (bool head : { false, true }) {
        OpenDownloadCommand ordinary{ sharedNodeId(0), head };
        BOOST_CHECK(ordinary.purpose == ContentPurpose::Attachment);
        ordinary.purpose = ContentPurpose::Preview;
        ShareDispatcherFixture fixture;
        PendingCompletion<OpenedDownload> pending;
        fixture.download = [&](VisitorContext, OpenSharedDownload cmd, Completion<OpenedDownload> cb) {
            BOOST_CHECK(cmd.purpose == ordinary.purpose && cmd.metadataOnly == ordinary.metadataOnly);
            return pending.accept(std::move(cb));
        };
        bool delivered = false;
        auto accepted = fixture.submit(VisitorContext{ sharingId<RequestId>('1'), {} },
                                       OpenSharedDownload{ { sharingId<ShareId>('1'), VisitToken::parse(std::string(43, 'A')).value() },
                                                           ordinary.id,
                                                           head,
                                                           ContentPurpose::Preview },
                                       [&](TaskCompletion<OpenedDownload> c) {
                                           auto& value = std::get<Result<OpenedDownload>>(c.outcome).value();
                                           BOOST_CHECK(!value.stream && !value.allowance);
                                           BOOST_CHECK_EQUAL(value.descriptor.blob.size.value(), 32769U);
                                           if (head)
                                               BOOST_CHECK(std::get<PreviewType>(value.presentation) == PreviewType::PlainText);
                                           else
                                               BOOST_CHECK(std::holds_alternative<PreviewUnsupported>(value.presentation));
                                           delivered = true;
                                       });
        BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(accepted));
        BOOST_REQUIRE(pending.start());
        ContentPresentation result = PreviewUnsupported{};
        if (head) result = PreviewType::PlainText;
        BOOST_REQUIRE(pending.finish(previewMetadata(kPreviewProbeBytes + 1, result)));
        BOOST_CHECK(delivered);
    }
}

// 剩余预算要传给仓储。查询资源耗尽不能误报业务超限，预算用完不再访问仓储。
BOOST_AUTO_TEST_CASE(save_reads_only_remaining_nodes) {
    struct Reader final : TreeReader {
        unsigned calls = 0;
        Result<TreeSnapshot> activeSubtree(NodeId, QueryBudget budget) override {
            ++calls;
            BOOST_CHECK(budget.activeTreeLimit == 1U);
            BOOST_CHECK_EQUAL(budget.candidates, kSearchCandidateLimit);
            if (calls == 1) return ErrorCode::QueryLimitExceeded;
            return sharedTree(1);
        }
        Result<TreeSnapshot> trashSubtree(TrashId, QueryBudget) override {
            BOOST_FAIL("unexpected trash read");
            return ErrorCode::InternalError;
        }
    } reader;
    ShareSaveBudget budget;
    BOOST_REQUIRE(budget.charge(999));
    BOOST_CHECK(budget.read(reader, sharedNodeId(0)).error().code == ErrorCode::QueryLimitExceeded);
    auto last = budget.read(reader, sharedNodeId(0));
    BOOST_REQUIRE(last);
    BOOST_REQUIRE(budget.charge(last.value().members.size()));
    BOOST_CHECK(budget.read(reader, sharedNodeId(0)).error().code == ErrorCode::TreeLimitExceeded);
    BOOST_CHECK_EQUAL(reader.calls, 2U);
}

// 样本恰好覆盖原文或首个窗口。声明 1 TiB 的对象也只需一个窗口，不分配整份文件。
BOOST_AUTO_TEST_CASE(preview_probe_requires_exact_prefix) {
    std::string sample(32769, 'a');
    for (auto bytes : { 0, 1, 32767, 32768, 32769 }) {
        auto size = FileLength::from(bytes).value();
        auto count = bytes > 32768 ? 32768U : static_cast<unsigned>(bytes);
        auto prefix = std::string_view(sample).substr(0, count);
        auto probe = PreviewProbe::from(size, prefix);
        BOOST_REQUIRE(probe);
        BOOST_CHECK_EQUAL(probe.value().fileSize().value(), bytes);
        BOOST_CHECK_EQUAL(probe.value().prefix().size(), count);
        if (count) BOOST_CHECK(PreviewProbe::from(size, prefix.substr(0, count - 1)).error().code == ErrorCode::IntegrityError);
        BOOST_CHECK(PreviewProbe::from(size, std::string_view(sample).substr(0, count + 1)).error().code == ErrorCode::InvalidArgument);
    }
    BOOST_CHECK_EQUAL(PreviewProbe::required(FileLength::from(kMaxFileBytes).value()), 32768U);
}
