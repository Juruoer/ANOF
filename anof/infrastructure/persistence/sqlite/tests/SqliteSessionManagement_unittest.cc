// 用独立连接验证登录管理的事务边界、索引和离线副本。
#define BOOST_TEST_MODULE SqliteSessionManagement
#include <anof/domain/identity/SessionSettings.h>
#include <anof/infrastructure/persistence/sqlite/SqliteMetadataInspection.h>
#include <anof/infrastructure/persistence/sqlite/SqliteMetadataSnapshot.h>
#include <anof/infrastructure/persistence/sqlite/SqliteStatement.h>
#include <anof/infrastructure/persistence/sqlite/tests/BootstrapFixture.h>
#include <anof/infrastructure/system/LinuxInstanceInitializer.h>
#include <anof/infrastructure/system/LinuxOfflineInstanceAccess.h>
#include <sqlite3.h>

#include <atomic>
#include <boost/test/unit_test.hpp>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <string_view>

#include "PlainProtection.h"

namespace anof::infrastructure::sqlite {
namespace {
using namespace testing;
std::int64_t scalar(SqliteConnection& db, std::string_view sql) {
    auto q = SqliteStatement::prepare(db, sql);
    BOOST_REQUIRE(q && q.value()->step().value());
    return q.value()->integer(0).value();
}
/// 在临时实例上完成引导和发布，每次核查持久结果都另开连接。
struct Fixture {
    BootstrapSeed seed = bootstrapSeed();
    UserId user = seed.adminUserId;
    UtcTime now = seed.createdAt;
    SessionCredential current{ SessionDigest({ 1 }), CredentialMode::Bearer };
    std::filesystem::path base, root, path;
    std::unique_ptr<SqliteConnection> db;
    bool active = false;
    Fixture() {
        char pattern[] = "/tmp/anof-sessions-XXXXXX";
        auto dir = ::mkdtemp(pattern);
        BOOST_REQUIRE(dir);
        base = dir;
        root = base / "source";
        std::filesystem::create_directory(root);
        std::filesystem::permissions(root, std::filesystem::perms::owner_all);
        path = root / ".anof/metadata.sqlite3";
        auto initializer = system::makeLinuxInstanceInitializer();
        BOOST_REQUIRE(initializer);
        auto lease = initializer.value()->create(root, seed.identity);
        BOOST_REQUIRE(lease);
        InstanceConfiguration cfg;
        cfg.developmentHttp = true;
        cfg.sessions.maxActivePerUser = ActiveSessionLimit::from(1).value();
        BOOST_REQUIRE(lease.value()->writeConfiguration(cfg));
        auto boot = makeSqliteInstanceBootstrap({ bootstrapBudget, { 0 } });
        BOOST_REQUIRE(boot);
        BOOST_REQUIRE(boot.value()->createCurrent(lease.value()->lease(), { copyBootstrapSeed(seed), ByteCount::from(1024).value() }));
        BOOST_REQUIRE(boot.value()->verifyComplete(lease.value()->lease(), seed.identity));
        BOOST_REQUIRE(lease.value()->publishFormat());
        BOOST_REQUIRE(lease.value()->clearPending());
        lease.value().reset();
        db = openSqliteDatabase(path, { 0 }).value();
    }
    ~Fixture() {
        db.reset();
        std::error_code ignored;
        std::filesystem::remove_all(base, ignored);
    }
    NewSession login(std::uint8_t n) const {
        return { SessionDigest({ n }), user, AuthEpoch{}, n == 1 ? CredentialMode::Bearer : CredentialMode::Cookie, now, now + std::chrono::hours(1), LoginOrigin{ AuthenticationSource::ipv4({ 192, 0, 2, 1 }), {} } };
    }
    void issue(unsigned total) {
        SqliteMetadataTransaction tx(*db, active, bootstrapBudget);
        BOOST_REQUIRE(tx.begin());
        for (unsigned i = 1; i <= total; ++i) BOOST_REQUIRE(tx.sessions().insert(login(static_cast<std::uint8_t>(i))));
        BOOST_REQUIRE(tx.commit());
    }
};
}  // namespace

// 验证公开标识的唯一约束、索引选择与结构损坏检测。
BOOST_FIXTURE_TEST_CASE(uuid_and_schema_evidence, Fixture) {
    issue(2);
    BOOST_CHECK_EQUAL(scalar(*db, "PRAGMA user_version"), kSqliteSchemaVersion);
    BOOST_CHECK_EQUAL(scalar(*db, "SELECT version FROM schema_info"), kSqliteSchemaVersion);
    BOOST_CHECK_EQUAL(scalar(*db, "SELECT count(DISTINCT session_id) FROM sessions WHERE substr(session_id,15,1)='4' AND substr(session_id,20,1) IN ('8','9','a','b')"), 2);
    for (auto value : { "NULL", "'00000000-0000-0000-0000-000000000000'", "'AAAAAAAA-AAAA-AAAA-AAAA-AAAAAAAAAAAA'", "'broken'", "(SELECT min(session_id) FROM sessions)" }) {
        auto result = db->execute(std::string("UPDATE sessions SET session_id=") + value);
        BOOST_REQUIRE(!result);
        BOOST_CHECK(result.error().code == ErrorCode::IntegrityError);
    }
    // 在真实插入之前占用候选标识，令外层语句命中唯一约束。
    BOOST_REQUIRE(db->execute(
        "CREATE TEMP TRIGGER collide BEFORE INSERT ON sessions BEGIN "
        "INSERT INTO sessions SELECT zeroblob(32),NEW.user_id,NEW.auth_epoch,NEW.expires_at,0,NEW.created_at,'cookie',NEW.session_id,NEW.source_ip,NULL,NULL; END"));
    {
        SqliteMetadataTransaction tx(*db, active, bootstrapBudget);
        BOOST_REQUIRE(tx.begin());
        auto failed = tx.sessions().insert(login(3));
        BOOST_REQUIRE(!failed);
        BOOST_CHECK(failed.error().code == ErrorCode::IntegrityError);
        BOOST_CHECK(!tx.commit());
    }
    BOOST_CHECK_EQUAL(scalar(*openSqliteDatabase(path).value(), "SELECT count(*) FROM sessions"), 2);
    auto checkPlan = [&](std::string_view sql, std::string_view expected) {
        auto plan = SqliteStatement::prepare(*db, sql).value();
        BOOST_REQUIRE(plan->step().value());
        auto detail = plan->text(3).value();
        BOOST_TEST_MESSAGE(detail);
        BOOST_CHECK(detail.find(expected) != std::string::npos);
    };
    checkPlan(
        "EXPLAIN QUERY PLAN SELECT session_id,credential_mode,created_at,expires_at,token_hash=?4 FROM sessions "
        "WHERE user_id=?1 AND revoked=0 AND auth_epoch=?2 AND expires_at>?3 LIMIT ?5",
        "SEARCH sessions USING INDEX sessions_user");
    checkPlan(
        "EXPLAIN QUERY PLAN SELECT s.token_hash FROM sessions s JOIN users u ON u.id=s.user_id "
        "WHERE s.revoked=1 OR s.expires_at<=?1 OR s.auth_epoch<>u.auth_epoch ORDER BY s.expires_at,s.token_hash LIMIT ?2",
        "sessions_expiry");
    BOOST_REQUIRE(db->execute("DROP INDEX sessions_user"));
    BOOST_CHECK(!verifySqliteSchema(*db));
}

// 达到列表硬上限仍能列全，多出一项时拒绝返回部分数据。
BOOST_FIXTURE_TEST_CASE(hard_limit_is_independent_of_issuance_policy, Fixture) {
    issue(kSessionListLimit);
    SqliteTransactionContext ctx(*db, active);
    BOOST_REQUIRE(ctx.begin());
    SqliteSessionRepository repo(ctx);
    auto rows = repo.listActive(user, current, now - std::chrono::hours(1));
    BOOST_REQUIRE(rows);
    BOOST_CHECK_EQUAL(rows.value().size(), kSessionListLimit);
    BOOST_REQUIRE(repo.insert(login(kSessionListLimit + 1)));
    auto exceeded = repo.listActive(user, current, now);
    BOOST_REQUIRE(!exceeded);
    BOOST_CHECK(exceeded.error().code == ErrorCode::IntegrityError);
    BOOST_CHECK(!ctx.commit());
}

// 过期边界与旧代次在列表、计数和清理中应保持一致。
BOOST_FIXTURE_TEST_CASE(stale_epoch_and_expiry_are_inactive_for_management_and_cleanup, Fixture) {
    issue(3);
    BOOST_REQUIRE(db->execute("UPDATE sessions SET auth_epoch=1 WHERE substr(token_hash,1,1)=x'02'"));
    {
        SqliteTransactionContext ctx(*db, active);
        BOOST_REQUIRE(ctx.begin());
        SqliteSessionRepository repo(ctx);
        auto result = repo.revokeOthers(user, { login(2).digest, CredentialMode::Cookie }, now);
        BOOST_REQUIRE(!result);
        BOOST_CHECK(result.error().code == ErrorCode::Unauthenticated);
    }
    SqliteTransactionContext ctx(*db, active);
    BOOST_REQUIRE(ctx.begin());
    SqliteSessionRepository repo(ctx);
    auto end = login(1).expiresAt;
    auto before = end - std::chrono::microseconds(1);
    BOOST_CHECK_EQUAL(repo.listActive(user, current, before).value().size(), 2);
    BOOST_CHECK_EQUAL(repo.countActive(user, before).value().value(), 2);
    BOOST_CHECK_EQUAL(repo.eraseInactive(before, PageSize{}).value().value(), 1);
    BOOST_CHECK_EQUAL(repo.countActive(user, end).value().value(), 0);
    BOOST_CHECK_EQUAL(repo.eraseInactive(end, PageSize::from(2).value()).value().value(), 2);
    BOOST_REQUIRE(ctx.commit());
}

// 竞争者在撤销事务释放前拿不到写锁，之后的新登录不应被先前操作撤销。
BOOST_FIXTURE_TEST_CASE(revoke_and_audit_share_one_writer, Fixture) {
    issue(3);
    auto observer = openSqliteDatabase(path, { 0 }).value();
    bool busy = false;
    BOOST_REQUIRE(db->execute("CREATE TEMP TRIGGER reject_audit BEFORE INSERT ON identity_audit_events BEGIN SELECT RAISE(ABORT,'injected'); END"));
    for (bool failure : { true, false }) {
        if (!failure) BOOST_REQUIRE(db->execute("DROP TRIGGER reject_audit"));
        SqliteMetadataTransaction tx(*db, active, bootstrapBudget);
        BOOST_REQUIRE(tx.begin());
        auto& repo = dynamic_cast<SessionManagementRepository&>(tx.sessions());
        BOOST_CHECK_EQUAL(repo.revokeOthers(user, current, now).value().value(), 2);
        BOOST_CHECK_EQUAL(scalar(*observer, "SELECT count(*) FROM sessions WHERE revoked=0"), 3);
        SqliteTransactionContext concurrent(*observer, busy);
        auto attempt = concurrent.begin();
        BOOST_REQUIRE(!attempt);
        BOOST_CHECK(attempt.error().code == ErrorCode::Retryable);
        auto audit = tx.identityAudit().append({ seed.requestId, now, SessionRevoked{ user, RevocationKind::Others, SessionCount::from(2).value() } });
        BOOST_CHECK_EQUAL(bool(audit), !failure);
        BOOST_CHECK_EQUAL(bool(tx.commit()), !failure);
    }
    SqliteTransactionContext next(*observer, busy);
    BOOST_REQUIRE(next.begin());
    SqliteSessionRepository later(next);
    BOOST_REQUIRE(later.insert(login(4)));
    BOOST_REQUIRE(next.commit());
    auto fresh = openSqliteDatabase(path).value();
    BOOST_CHECK_EQUAL(scalar(*fresh, "SELECT count(*) FROM identity_audit_events WHERE action='session_revoked'"), 1);
    BOOST_CHECK_EQUAL(scalar(*fresh, "SELECT count(*) FROM sessions WHERE revoked=0"), 2);
}

// WAL 已持久化后丢失回执，只在另一连接查证，不重放撤销请求。
BOOST_FIXTURE_TEST_CASE(unknown_commit_preserves_revoke_and_single_audit, Fixture) {
    issue(2);
    {
        SqliteMetadataTransaction tx(*db, active, bootstrapBudget);
        BOOST_REQUIRE(tx.begin());
        auto& repo = dynamic_cast<SessionManagementRepository&>(tx.sessions());
        auto rows = repo.listActive(user, current, now).value();
        BOOST_REQUIRE_EQUAL(rows.size(), 2);
        auto target = rows[0].current ? rows[1].id : rows[0].id;
        BOOST_REQUIRE(repo.revokeOther(user, current, target, now));
        BOOST_REQUIRE(tx.identityAudit().append({ seed.requestId, now, SessionRevoked{ user, RevocationKind::Single, SessionCount::from(1).value() } }));
        sqlite3_wal_hook(db->handle(), [](void*, sqlite3* handle, const char*, int) {
            sqlite3_wal_hook(handle, nullptr, nullptr);
            return SQLITE_IOERR; }, nullptr);
        auto commit = tx.commit();
        BOOST_REQUIRE(!commit);
        BOOST_CHECK(commit.error().code == ErrorCode::CommitOutcomeUnknown);
        BOOST_CHECK(!db->usable());
    }
    db = openSqliteDatabase(path).value();
    BOOST_CHECK_EQUAL(scalar(*db, "SELECT count(*) FROM identity_audit_events WHERE action='session_revoked'"), 1);
    SqliteTransactionContext ctx(*db, active);
    BOOST_REQUIRE(ctx.beginRead());
    auto rows = SqliteSessionRepository(ctx).listActive(user, current, now).value();
    BOOST_REQUIRE_EQUAL(rows.size(), 1);
    BOOST_CHECK(rows.front().current);
}

// 检查与备份只清除副本中的登录，保留源实例登录。
BOOST_FIXTURE_TEST_CASE(inspection_and_normalization_keep_source_sessions, Fixture) {
    issue(2);
    db.reset();
    std::atomic<bool> cancelled{ false };
    MaintenanceContext call{ seed.identity.operationId, cancelled };
    auto protection = plainProtection(root);
    auto access = system::makeLinuxOfflineInstanceAccess(*protection).value();
    auto lease = access->acquireExisting(call, root);
    BOOST_REQUIRE(lease);
    std::filesystem::create_directory(base / "work");
    std::filesystem::permissions(base / "work", std::filesystem::perms::owner_all);
    auto capture = access->captureInspection(call, *lease.value(), base / "work");
    BOOST_REQUIRE(capture);
    auto inspection = makeSqliteMetadataInspection(*protection).value();
    auto reader = inspection->open(call, *capture.value());
    BOOST_REQUIRE(reader);
    auto report = reader.value()->summary(call);
    BOOST_REQUIRE(report);
    auto identity = reader.value()->identity(call);
    BOOST_REQUIRE(identity);
    BOOST_CHECK(identity.value().schemaVersion == kSqliteSchemaVersion);
    BOOST_CHECK(identity.value().formatVersion == kSqliteSchemaVersion);
    BOOST_CHECK(report.value().status() == MaintenanceReportStatus::Healthy);
    auto destination = access->acquireDestination(call, root, base / "backup");
    BOOST_REQUIRE(destination);
    auto snapshot = makeSqliteMetadataSnapshot(*protection, bootstrapBudget).value();
    BOOST_REQUIRE(snapshot->exportConsistent(call, *lease.value(), *destination.value()));
    BOOST_REQUIRE(snapshot->normalizeBackup(call, *destination.value()));
    BOOST_REQUIRE(snapshot->verifyBackup(call, *destination.value()));
    // 已核验的备份为 DELETE 日志模式，不能按在线 WAL 实例打开。
    auto copy = SqliteConnection::open(destination.value()->staging() / "metadata.sqlite3", {}, SqliteOpenMode::BackupRead);
    BOOST_REQUIRE(copy);
    BOOST_CHECK_EQUAL(scalar(*copy.value(), "SELECT count(*) FROM sessions"), 0);
    BOOST_CHECK_EQUAL(scalar(*openSqliteDatabase(path).value(), "SELECT count(*) FROM sessions WHERE revoked=0"), 2);
}
}  // namespace anof::infrastructure::sqlite
