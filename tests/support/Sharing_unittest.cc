// 检查分享期限、恢复历史、名额和异步端口的边界。
#define BOOST_TEST_MODULE AnofSharing
#include <anof/application/maintenance/PrepareInstance.h>
#include <anof/application/ports/HistoryDeletion.h>
#include <anof/application/ports/HistoryDeletionDispatcher.h>
#include <anof/application/ports/OverviewDispatcher.h>
#include <anof/application/ports/ShareMaintenance.h>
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
    PendingCompletion<ShareGrant> exchange;
    shares.open = [&](VisitorContext, OpenShare, Completion<ShareGrant> done) { return exchange.accept(std::move(done)); };
    bool notified = false;
    auto link = SharingClock{}.sample();
    auto submit = shares.submit(VisitorContext{ sharingId<RequestId>('1'), {} },
                                OpenShare{ link.id, ShareToken::parse(std::string(43, 'A')).value(), VisitMode::Token, {}, AuthenticationSource::ipv4({ 1, 2, 3, 4 }) },
                                [&](TaskCompletion<ShareGrant> c) { notified = std::get<Result<ShareGrant>>(c.outcome).error().code == ErrorCode::SharePasswordInvalid; });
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
