// 在正式建库结构上验证跨来源分页、来源隐私、事务边界、保留及组成计量。
#define BOOST_TEST_MODULE SqliteActivity
#include <anof/application/ports/SessionManagementRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteAuditRetention.h>
#include <anof/infrastructure/persistence/sqlite/SqliteMetadataReadSnapshot.h>
#include <anof/infrastructure/persistence/sqlite/SqliteMetadataSnapshot.h>
#include <anof/infrastructure/persistence/sqlite/SqliteStatement.h>
#include <anof/infrastructure/persistence/sqlite/tests/DeletionFixture.h>
#include <anof/infrastructure/persistence/sqlite/tests/PlainProtection.h>
#include <anof/infrastructure/persistence/sqlite/tests/SqliteTestMetadataBackend.h>
#include <anof/infrastructure/system/LinuxOfflineInstanceAccess.h>
#include <sqlite3.h>
#include <tests/persistence_contract/ActivitySamples.h>
#include <tests/support/ActivityFixture.h>

#include <boost/test/unit_test.hpp>
#include <thread>

namespace anof::infrastructure::sqlite::testing {
namespace {
using anof::testing::ActivityFixture;
template <class T>
T take(Result<T> r) {
    BOOST_REQUIRE(r);
    return std::move(r).value();
}
std::int64_t scalar(SqliteConnection& db, std::string_view sql) {
    auto q = take(SqliteStatement::prepare(db, sql));
    BOOST_REQUIRE(take(q->step()));
    return take(q->integer(0));
}
struct Fixture {
    ActivityFixture data;
    UserId first = data.first, second = data.second;
    RequestId request = data.request;
    InstanceId instance = data.instance;
    LoginOrigin desktop = data.desktop;
    RequestContext invalid = data.invalid;
    UtcTime now() const { return data.now(); }
    SqliteTestMetadataBackend backend;
    std::unique_ptr<SqliteConnection> db;
    std::unique_ptr<MetadataStore> store;
    explicit Fixture(bool tree = false) {
        auto seed = anof::testing::sharedTreeSeed(first, second, now());
        if (!tree) {
            seed.blobs.clear();
            seed.nodes.clear();
            seed.spaces.clear();
            seed.quotas.clear();
        }
        BOOST_REQUIRE(backend.reset(seed));
        db = take(openSqliteDatabase(backend.databasePath()));
        BOOST_REQUIRE_EQUAL(scalar(*db, "PRAGMA user_version"), 15);
        BOOST_REQUIRE_EQUAL(scalar(*db, "SELECT version FROM schema_info"), 15);
        if (tree) sql("UPDATE storage_accounting SET retained_bytes=65538");
        store = take(backend.connect());
    }
    void sql(const std::string& text) { BOOST_REQUIRE(db->execute(text)); }
    ActivityQuery query(ActivityScope scope = ActivityScope::Admin) {
        return { { instance, first, scope, {}, {}, {}, {}, {}, {} }, {}, now(), {} };
    }
    auto audit(const ActivityQuery& q) {
        auto read = take(store->beginRead());
        return take(dynamic_cast<ActivityReader&>(*read).auditEvents(q));
    }
    void login() {
        auto tx = take(store->beginWrite());
        BOOST_REQUIRE(tx->sessions().insert({ invalid.credential.digest, first, {}, CredentialMode::Bearer, now(), now() + std::chrono::hours(1), desktop }));
        BOOST_REQUIRE(tx->identityAudit().append({ request, now(), SessionCreated{ first, LoginFact{ CredentialMode::Bearer, desktop } } }));
        BOOST_REQUIRE(tx->commit());
    }
};
BOOST_AUTO_TEST_CASE(six_sources_seek_retention_and_visibility) {
    Fixture f;
    auto tx = take(f.store->beginWrite());
    BOOST_REQUIRE(tx->identityAudit().append({ f.request, f.now(), UserEnabled{ f.first, f.first } }));
    BOOST_REQUIRE(tx->identityAudit().append({ f.request, f.now(), DisplayNameChanged{ f.first } }));
    auto& transfers = dynamic_cast<SqliteMetadataTransaction&>(*tx).transferAudit();
    TransferEvent budget{ TransferEventKind::StorageLimit, f.request, f.first, {}, f.now(), {}, SettingChange<ByteCount>{ {}, take(ByteCount::from(99)) } };
    BOOST_REQUIRE(transfers.append(budget));
    budget.budget->before = budget.budget->after;
    BOOST_REQUIRE(transfers.append(budget));
    BOOST_REQUIRE(tx->commit());
    tx.reset();
    const auto a = "'" + f.first.toString() + "'", b = "'" + f.second.toString() + "'", r = "'" + f.request.toString() + "'";
    f.sql("INSERT INTO deletion_audit_events(user_id,actor_id,request_id,kind,occurred_at) VALUES(" + b + "," + a + "," + r +
          ",1,1800000000000000);"
          "INSERT INTO transfer_policy_audit_events(request_id,occurred_at,actor_id,kind,user_id,new_up,old_revision,new_revision) VALUES(" +
          r + ",1800000000000000," + a + ",0," + b +
          ",3,1,2);"
          "INSERT INTO user_limit_audit_events(operation_id,actor,old_limit,new_limit,occurred_at) VALUES(" +
          r +
          ",'local_operator',10,20,1800000000000000);"
          "INSERT INTO maintenance_audit_events(actor,run_id,operation_id,kind,outcome,occurred_at) VALUES('local_operator'," +
          r + "," + r + ",0,1,1800000000000000),('local_operator'," + r + "," + r + ",5,1,1800000000000001)");
    auto q = f.query();
    auto all = f.audit(q);
    BOOST_REQUIRE_EQUAL(all.items.size(), 6);
    for (int i = 0; i < 6; ++i) BOOST_CHECK_EQUAL(static_cast<int>(all.items[static_cast<std::size_t>(i)].position.source), i + 1);
    BOOST_CHECK(!all.items[1].actorId && all.items[1].actor == ActivityActor::System);
    BOOST_CHECK_EQUAL(std::get<ConcurrencyChangeDetail>(all.items[2].details).after->value(), 3);
    BOOST_CHECK_EQUAL(std::get<SettingChange<ByteCount>>(all.items[3].details).after.value(), 99);
    BOOST_CHECK_EQUAL(std::get<SettingChange<UserLimit>>(all.items[4].details).before.value(), 10);
    BOOST_CHECK(std::get<RepairOutcome>(all.items.back().details) == RepairOutcome::Confirmed);
    q.binding.related = f.first;
    BOOST_CHECK_EQUAL(f.audit(q).items.size(), 3);
    q.binding.related = f.second;
    BOOST_CHECK_EQUAL(f.audit(q).items.size(), 2);
    q.binding.related.reset();
    q.binding.limit = take(PageSize::from(2));
    auto first = f.audit(q);
    BOOST_REQUIRE(first.next);
    q.after = first.next;
    f.sql("DELETE FROM deletion_audit_events");
    auto next = f.audit(q);
    BOOST_REQUIRE(next.next);
    BOOST_CHECK(next.items.front().type == ActivityType::UploadLimitChanged);
    q.after = next.next;
    auto last = f.audit(q);
    BOOST_CHECK(!last.next && last.items.size() == 2);
    q = f.query();
    q.binding.from = f.now();
    q.binding.to = f.now() + std::chrono::microseconds(1);
    q.binding.category = ActivityCategory::Quota;
    BOOST_CHECK_EQUAL(f.audit(q).items.size(), 1);
    q.binding.to.reset();
    q.binding.from = f.now() + std::chrono::microseconds(1);
    BOOST_CHECK(f.audit(q).items.empty());
}
BOOST_AUTO_TEST_CASE(origin_batch_count_and_unknown_commit) {
    Fixture f;
    f.login();
    auto read = take(f.store->beginRead());
    auto& sessions = dynamic_cast<SessionManagementReader&>(read->sessions());
    auto list = take(sessions.listActive(f.first, f.invalid.credential, f.now()));
    BOOST_REQUIRE_EQUAL(list.size(), 1);
    BOOST_REQUIRE(list[0].origin && list[0].current);
    BOOST_CHECK(list[0].origin->source == f.desktop.source);
    BOOST_CHECK(!sessions.listActive(f.second, f.invalid.credential, f.now()));
    read.reset();
    bool active = false;
    {
        SqliteMetadataTransaction tx(*f.db, active, bootstrapBudget);
        BOOST_REQUIRE(tx.begin());
        for (int n : { 0, 1 }) BOOST_REQUIRE(tx.identityAudit().append({ f.request, f.now(), SessionRevoked{ f.first, RevocationKind::Others, take(SessionCount::from(n)) } }));
        sqlite3_wal_hook(f.db->handle(), [](void*, sqlite3*, const char*, int) { return SQLITE_IOERR; }, nullptr);
        auto commit = tx.commit();
        BOOST_REQUIRE(!commit);
        BOOST_CHECK(commit.error().code == ErrorCode::CommitOutcomeUnknown);
    }
    f.db.reset();
    f.store = take(f.backend.connect());
    read = take(f.store->beginRead());
    auto& reader = dynamic_cast<ActivityReader&>(*read);
    auto q = f.query(ActivityScope::Self);
    q.binding.limit = take(PageSize::from(1));
    auto page = take(reader.securityEvents(q));
    BOOST_REQUIRE(page.next);
    BOOST_CHECK(page.items[0].type == ActivityType::OtherSessionsRevoked);
    BOOST_CHECK_EQUAL(std::get<SessionCount>(page.items[0].details).value(), 1);
    q.after = page.next;
    auto last = take(reader.securityEvents(q));
    BOOST_REQUIRE(last.items.size() == 1 && !last.next);
    BOOST_CHECK(std::get<LoginDetail>(last.items[0].details).origin->source == f.desktop.source);
    read.reset();
    auto tx = take(f.store->beginWrite());
    BOOST_CHECK(!tx->identityAudit().append({ f.request, f.now(), SessionCreated{ f.first, LoginFact{ static_cast<CredentialMode>(9), f.desktop } } }));
    BOOST_CHECK(!tx->commit());
}
BOOST_AUTO_TEST_CASE(retention_rotation_restart_and_high_water) {
    Fixture f;
    f.login();
    auto r = "'" + f.request.toString() + "'";
    f.sql("INSERT INTO user_limit_audit_events(operation_id,actor,old_limit,new_limit,occurred_at) VALUES(" + r + ",'local_operator',1,2,1800000000000000)");
    auto cleanup = take(openSqliteAuditRetention(f.backend.databasePath()));
    AuditRetentionRequest q{ f.now(), take(AuditBatchSize::from(1)) };
    BOOST_CHECK_EQUAL(take(cleanup->eraseExpired(q)).removed.value(), 0);
    q.before += std::chrono::microseconds(1);
    f.sql("CREATE TRIGGER reject BEFORE DELETE ON identity_audit_events BEGIN SELECT RAISE(ABORT,'reject'); END");
    BOOST_CHECK(!cleanup->eraseExpired(q));
    f.sql("DROP TRIGGER reject");
    BOOST_REQUIRE(take(cleanup->eraseExpired(q)).more);
    BOOST_CHECK_EQUAL(scalar(*f.db, "SELECT count(*) FROM identity_audit_events"), 0);
    auto tx = take(f.store->beginWrite());
    BOOST_REQUIRE(tx->identityAudit().append({ f.request, f.now() - std::chrono::seconds(1), DisplayNameChanged{ f.first } }));
    BOOST_REQUIRE(tx->commit());
    BOOST_CHECK_EQUAL(scalar(*f.db, "SELECT sequence FROM identity_audit_events"), 2);
    BOOST_REQUIRE(take(cleanup->eraseExpired(q)).more);
    BOOST_CHECK_EQUAL(scalar(*f.db, "SELECT count(*) FROM user_limit_audit_events"), 0);
    cleanup.reset();
    cleanup = take(openSqliteAuditRetention(f.backend.databasePath()));
    BOOST_CHECK_EQUAL(take(cleanup->eraseExpired(q)).removed.value(), 1);
    BOOST_CHECK_EQUAL(take(cleanup->eraseExpired(q)).removed.value(), 0);
    BOOST_CHECK_EQUAL(scalar(*f.db, "SELECT count(*) FROM sessions"), 1);
    f.sql("PRAGMA user_version=14");
    BOOST_CHECK(!verifySqliteSchema(*f.db));
}
BOOST_AUTO_TEST_CASE(composition_and_query_budgets) {
    Fixture f(true);
    auto snap = take(f.store->beginRead());
    auto& reader = dynamic_cast<ActivityReader&>(*snap);
    QueryBudget budget;
    budget.candidates = 10;
    auto fail = reader.storageComposition(f.now(), budget);
    BOOST_REQUIRE(!fail);
    BOOST_CHECK(fail.error().code == ErrorCode::QueryLimitExceeded);
    budget.candidates = 11;
    auto stats = take(reader.storageComposition(f.now(), budget));
    BOOST_CHECK_EQUAL(stats.live.files.value(), 3);
    BOOST_CHECK_EQUAL(stats.live.directories.value(), 1);
    BOOST_CHECK_EQUAL(stats.trash.files.value(), 2);
    BOOST_CHECK_EQUAL(stats.trash.directories.value(), 2);
    BOOST_CHECK_EQUAL(stats.trash.logicalBytes.value(), 65538);
    BOOST_CHECK_EQUAL(stats.content.uniqueObjects.value(), 3);
    BOOST_CHECK_EQUAL(stats.content.sharedObjects.value(), 1);
    BOOST_CHECK_EQUAL(take(stats.savings()).savedBytes.value(), 65538);
    BOOST_CHECK_EQUAL(take(stats.savings()).extraReferences.value(), 2);
    budget.instructions = 1;
    fail = reader.storageComposition(f.now(), budget);
    BOOST_REQUIRE(!fail);
    BOOST_CHECK(fail.error().code == ErrorCode::QueryLimitExceeded);
    BOOST_CHECK(reader.storageComposition(f.now(), {}));
    f.sql("UPDATE storage_accounting SET retained_bytes=65537");
    BOOST_CHECK(reader.storageComposition(f.now(), {}));
    snap.reset();
    snap = take(f.store->beginRead());
    auto damaged = dynamic_cast<ActivityReader&>(*snap).storageComposition(f.now(), {});
    BOOST_REQUIRE(!damaged);
    BOOST_CHECK(damaged.error().code == ErrorCode::IntegrityError);
}
BOOST_AUTO_TEST_CASE(conditions_settings_and_snapshot_limits) {
    Fixture f(true);
    auto seed = anof::testing::sharedTreeSeed(f.first, f.second, f.now());
    auto tx = take(f.store->beginWrite());
    auto& audit = tx->identityAudit();
    QuotaDelta old{ take(ByteCount::from(70000)), take(NodeCount::from(11)) };
    QuotaDelta changed{ take(ByteCount::from(80000)), take(NodeCount::from(12)) };
    QuotaChanged delta{ f.first, SpaceQuota{ seed.spaces[1].id }, f.second, QuotaChangeDetail{ old, changed } };
    BOOST_REQUIRE(audit.append({ f.request, f.now(), delta }));
    delta.scope = PublicContributionQuota{ seed.spaces.back().id, f.second };
    BOOST_REQUIRE(audit.append({ f.request, f.now(), delta }));
    delta.scope = SpaceQuota{ seed.spaces.back().id };
    delta.subject.reset();
    BOOST_REQUIRE(audit.append({ f.request, f.now(), delta }));
    delta.limits.before = changed;
    BOOST_REQUIRE(audit.append({ f.request, f.now(), delta }));
    auto before = take(QuotaDefaults::from(old, changed)), after = take(QuotaDefaults::from(changed, old));
    auto instance = take(InstanceId::parse("12345678-1234-4234-8234-123456789abc"));
    BOOST_REQUIRE(audit.append({ f.request, f.now(), QuotaDefaultsChanged{ f.first, instance, SettingChange<QuotaDefaults>{ before, after } } }));
    BOOST_REQUIRE(tx->commit());
    tx.reset();
    auto read = take(f.store->beginRead());
    auto& reader = dynamic_cast<ActivityReader&>(*read);
    auto q = f.query();
    q.budget.candidates = 3;
    auto over = reader.auditEvents(q);
    BOOST_REQUIRE(!over);
    BOOST_CHECK(over.error().code == ErrorCode::QueryLimitExceeded);
    q.budget.candidates = 4;
    auto page = take(reader.auditEvents(q));
    BOOST_REQUIRE_EQUAL(page.items.size(), 4);
    BOOST_CHECK(std::get<SettingChange<QuotaDefaults>>(page.items[0].details).after == after);
    BOOST_CHECK(!page.items[1].subjectId);
    q.binding.scope = ActivityScope::Member;
    q.binding.target = f.second;
    auto personal = take(reader.securityEvents(q));
    BOOST_REQUIRE_EQUAL(personal.items.size(), 2);
    BOOST_CHECK(personal.items[0].type == ActivityType::ContributionQuotaChanged);
    BOOST_CHECK(std::get<QuotaChangeDetail>(personal.items[1].details).before.bytes == old.bytes);
    q.budget.instructions = 1;
    auto failed = reader.securityEvents(q);
    BOOST_REQUIRE(!failed);
    BOOST_CHECK(failed.error().code == ErrorCode::QueryLimitExceeded);
    read.reset();
    tx = take(f.store->beginWrite());
    delta.scope = SpaceQuota{ seed.spaces[1].id };
    delta.subject = f.first;
    BOOST_CHECK(!tx->identityAudit().append({ f.request, f.now(), delta }));
    BOOST_CHECK(!tx->commit());
}
BOOST_AUTO_TEST_CASE(deletion_suppresses_origins_and_reused_login_cannot_see_history) {
    DeletionFixture f;
    ActivityFixture data;
    auto store = take(openSqliteAccountDeletionStore(f.database(), { bootstrapBudget, {} }));
    auto tx = take(store->beginDeletionWrite());
    auto member = f.accounts.member;
    auto id = member.id;
    auto now = f.accounts.now;
    FailedLoginSample sample{ id, {}, data.request, now, { CredentialMode::Cookie, data.unknown } };
    BOOST_REQUIRE(take(dynamic_cast<FailedLoginRepository&>(tx->identityAudit()).appendIfCurrent(sample)));
    auto task = take(tx->deletions().accept({ id, {}, f.accounts.administrator, data.request, now }));
    task = take(tx->deletions().finishTransfers({ id, task.revision }, now));
    task = take(tx->deletions().purgePrivateBatch({ id, task.revision }, now));
    take(tx->deletions().finalize({ id, task.revision }, now));
    BOOST_REQUIRE(tx->commit());
    tx.reset();
    tx = take(store->beginDeletionWrite());
    member.id = bootstrapId<UserId>(14);
    BOOST_REQUIRE(tx->users().insert({ member, std::move(bootstrapSeed().encodedPassword), {} }));
    BOOST_CHECK(!take(dynamic_cast<FailedLoginRepository&>(tx->identityAudit()).appendIfCurrent(sample)));
    BOOST_REQUIRE(tx->commit());
    tx.reset();
    auto read = take(store->beginRead());
    auto& reader = dynamic_cast<ActivityReader&>(*read);
    ActivityQuery q{ { data.instance, member.id, ActivityScope::Self, {}, {}, {}, {}, {}, {} }, {}, now, {} };
    BOOST_CHECK(take(reader.securityEvents(q)).items.empty());
    q.binding.scope = ActivityScope::Member;
    q.binding.viewer = f.accounts.administrator;
    q.binding.target = id;
    auto page = take(reader.securityEvents(q));
    BOOST_REQUIRE_EQUAL(page.items.size(), 3);
    BOOST_CHECK(!std::get<LoginDetail>(page.items.front().details).origin);
}
BOOST_AUTO_TEST_CASE(backup_keeps_history_and_sequence_but_drops_live_credentials) {
    DeletionFixture f, other;
    auto original = take(openSqliteAccountDeletionStore(f.database(), { bootstrapBudget, {} }));
    {
        auto read = take(original->beginRead());
        auto empty = take(dynamic_cast<ActivityReader&>(*read).storageComposition(f.accounts.now, {}));
        BOOST_CHECK(!empty.live.files.value() && !empty.live.directories.value() && !empty.content.uniqueObjects.value() && !empty.ledger.retained.value());
    }
    original.reset();
    auto source = take(openSqliteDatabase(f.database()));
    bool active = false;
    {
        SqliteMetadataTransaction tx(*source, active, bootstrapBudget);
        BOOST_REQUIRE(tx.begin());
        ActivityFixture data;
        BOOST_REQUIRE(tx.identityAudit().append({ data.request, data.now(), SessionCreated{ f.accounts.member.id, LoginFact{ CredentialMode::Bearer, data.desktop } } }));
        BOOST_REQUIRE(tx.identityAudit().append({ data.request, data.now(), DisplayNameChanged{ f.accounts.member.id } }));
        BOOST_REQUIRE(tx.commit());
    }
    BOOST_REQUIRE(source->execute("DELETE FROM identity_audit_events WHERE action='display_name_changed'"));
    auto watermark = scalar(*source, "SELECT seq FROM sqlite_sequence WHERE name='identity_audit_events'");
    std::atomic<bool> cancelled{ false };
    MaintenanceContext call{ bootstrapId<OperationId>(11), cancelled };
    auto protection = plainProtection(f.root);
    auto access = take(system::makeLinuxOfflineInstanceAccess(*protection));
    auto target = access->acquireDestination(call, f.root, other.root / "backup");
    BOOST_REQUIRE(target);
    auto path = target.value()->staging() / "metadata.sqlite3";
    {
        auto copy = take(SqliteConnection::open(path, {}, SqliteOpenMode::Create));
        auto* backup = sqlite3_backup_init(copy->handle(), "main", source->handle(), "main");
        BOOST_REQUIRE(backup);
        BOOST_REQUIRE_EQUAL(sqlite3_backup_step(backup, -1), SQLITE_DONE);
        BOOST_REQUIRE_EQUAL(sqlite3_backup_finish(backup), SQLITE_OK);
    }
    std::filesystem::permissions(path, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
    auto snapshot = take(makeSqliteMetadataSnapshot(*protection, bootstrapBudget));
    BOOST_REQUIRE(snapshot->normalizeBackup(call, *target.value()));
    BOOST_REQUIRE(snapshot->verifyBackup(call, *target.value()));
    auto copy = take(SqliteConnection::open(path, {}, SqliteOpenMode::MaintenanceCopy));
    BOOST_CHECK_EQUAL(scalar(*copy, "SELECT count(*) FROM sessions"), 0);
    BOOST_CHECK_EQUAL(scalar(*source, "SELECT count(*) FROM sessions"), 1);
    BOOST_CHECK_EQUAL(scalar(*copy, "SELECT seq FROM sqlite_sequence WHERE name='identity_audit_events'"), watermark);
    BOOST_CHECK_EQUAL(scalar(*copy, "SELECT count(*) FROM identity_audit_events WHERE length(source_ip)=16 AND client_name='Desktop'"), 1);
}
// 一次提交破坏回收树时，用户审计和节点修改必须一起撤销。
BOOST_AUTO_TEST_CASE(trash_integrity_and_reference_transitions) {
    Fixture f(true);
    bool active = false;
    {
        SqliteMetadataTransaction tx(*f.db, active, bootstrapBudget);
        BOOST_REQUIRE(tx.begin());
        BOOST_REQUIRE(tx.identityAudit().append({ f.request, f.now(), DisplayNameChanged{ f.first } }));
        f.sql("UPDATE nodes SET parent_id=(SELECT id FROM nodes WHERE name='live') WHERE name='nested'");
        BOOST_CHECK(!tx.commit());
    }
    BOOST_CHECK_EQUAL(scalar(*f.db, "SELECT count(*) FROM identity_audit_events"), 0);
    auto stats = [&] {
        auto read = take(f.store->beginRead());
        return take(dynamic_cast<ActivityReader&>(*read).storageComposition(f.now(), {}));
    };
    f.sql(
        "BEGIN; UPDATE nodes SET trashed=0,trash_entry_id=NULL,parent_id=CASE WHEN parent_id IS NULL THEN "
        "(SELECT original_parent_id FROM trash_entries) ELSE parent_id END WHERE trashed=1;DELETE FROM trash_entries;COMMIT");
    auto restored = stats();
    BOOST_CHECK_EQUAL(restored.live.files.value(), 5);
    BOOST_CHECK_EQUAL(restored.live.directories.value(), 3);
    BOOST_CHECK_EQUAL(restored.live.logicalBytes.value(), 131076);
    BOOST_CHECK_EQUAL(restored.trash.files.value(), 0);
    BOOST_CHECK_EQUAL(take(restored.savings()).savedBytes.value(), 65538);
    f.sql("DELETE FROM nodes WHERE name IN ('saved','copy','nested','removed')");
    auto purged = stats();
    BOOST_CHECK_EQUAL(purged.live.files.value(), 3);
    BOOST_CHECK_EQUAL(purged.content.sharedObjects.value(), 0);
    BOOST_CHECK_EQUAL(take(purged.savings()).savedBytes.value(), 0);
    f.sql("BEGIN; UPDATE blobs SET revision=revision+1,unreferenced_at=updated_at WHERE id=(SELECT blob_id FROM nodes WHERE name='B');DELETE FROM nodes WHERE name='B';COMMIT");
    auto pending = stats();
    BOOST_CHECK_EQUAL(pending.content.uniqueObjects.value(), 2);
    BOOST_CHECK_EQUAL(pending.content.uniqueBytes.value(), 32769);
    BOOST_CHECK_EQUAL(pending.ledger.retained.value(), 65538);
    BOOST_CHECK_EQUAL(pending.gc.pendingBytes.value(), 32769);
}
BOOST_AUTO_TEST_CASE(corrupted_origin_and_sequence_are_rejected) {
    Fixture f;
    f.login();
    BOOST_CHECK(!f.db->execute("UPDATE identity_audit_events SET source_ip=zeroblob(17)"));
    f.sql("UPDATE sqlite_sequence SET seq=0 WHERE name='identity_audit_events'");
    BOOST_CHECK(!verifySqliteSchema(*f.db));
    f.sql("UPDATE sqlite_sequence SET seq=1 WHERE name='identity_audit_events'");
    BOOST_REQUIRE(verifySqliteSchema(*f.db));
    f.sql("PRAGMA ignore_check_constraints=ON;UPDATE identity_audit_events SET platform=9;PRAGMA ignore_check_constraints=OFF");
    auto read = take(f.store->beginRead());
    auto page = dynamic_cast<ActivityReader&>(*read).securityEvents(f.query(ActivityScope::Self));
    BOOST_REQUIRE(!page);
    BOOST_CHECK(page.error().code == ErrorCode::IntegrityError);
    BOOST_CHECK(!verifySqliteSchema(*f.db));
}
BOOST_AUTO_TEST_CASE(missing_reference_and_overflow_are_integrity_errors) {
    for (bool missing : { false, true }) {
        Fixture f(true);
        if (missing)
            f.sql("PRAGMA foreign_keys=OFF;DROP TRIGGER blobs_no_referenced_delete;DELETE FROM blobs WHERE size=0");
        else
            f.sql("PRAGMA ignore_check_constraints=ON; UPDATE blobs SET charged_bytes=9223372036854775807,revision=revision+1,state=2 WHERE size>0");
        auto read = take(f.store->beginRead());
        auto stats = dynamic_cast<ActivityReader&>(*read).storageComposition(f.now(), {});
        BOOST_REQUIRE(!stats);
        BOOST_CHECK(stats.error().code == ErrorCode::IntegrityError);
    }
}
BOOST_AUTO_TEST_CASE(sampling_rechecks_original_enabled_and_all_versions) {
    Fixture f;
    auto tx = take(f.store->beginWrite());
    FailedLoginSample sample{ f.second, {}, f.request, f.now(), { CredentialMode::Bearer, f.desktop } };
    auto& writer = dynamic_cast<FailedLoginRepository&>(tx->identityAudit());
    sample.expected.userRevision = take(Revision::from(2));
    BOOST_CHECK(!take(writer.appendIfCurrent(sample)));
    sample.expected = {};
    sample.expected.passwordVersion = take(PasswordVersion::from(2));
    BOOST_CHECK(!take(writer.appendIfCurrent(sample)));
    sample.expected = {};
    auto disabled = take(tx->users().setEnabled(f.second, {}, false, f.now()));
    sample.expected.userRevision = disabled.revision;
    sample.expected.authEpoch = disabled.authEpoch;
    BOOST_CHECK(!take(writer.appendIfCurrent(sample)));
    BOOST_REQUIRE(tx->commit());
    BOOST_CHECK_EQUAL(scalar(*f.db, "SELECT count(*) FROM identity_audit_events"), 0);
}
// 多来源共享一次候选预算，预算失败之后仍可读取同一快照。
BOOST_AUTO_TEST_CASE(filtered_page_crosses_timestamps_and_budget_is_shared) {
    Fixture f;
    auto tx = take(f.store->beginWrite());
    auto later = f.now() + std::chrono::microseconds(1);
    for (auto at : { f.now(), later }) BOOST_REQUIRE(tx->identityAudit().append({ f.request, at, UserEnabled{ f.first, f.second } }));
    BOOST_REQUIRE(tx->commit());
    f.sql("INSERT INTO deletion_audit_events(user_id,actor_id,request_id,kind,occurred_at) VALUES('" + f.second.toString() + "','" + f.first.toString() + "','" + f.request.toString() + "',0,1800000000000001)");
    auto read = take(f.store->beginRead());
    auto& reader = dynamic_cast<ActivityReader&>(*read);
    auto q = f.query();
    q.budget.candidates = 2;
    auto fail = reader.auditEvents(q);
    BOOST_REQUIRE(!fail);
    BOOST_CHECK(fail.error().code == ErrorCode::QueryLimitExceeded);
    q.budget.candidates = 3;
    q.binding.limit = take(PageSize::from(1));
    auto first = take(reader.auditEvents(q));
    BOOST_REQUIRE(first.next && first.items[0].type == ActivityType::UserEnabled);
    q.after = first.next;
    auto second = take(reader.auditEvents(q));
    BOOST_REQUIRE(second.next && second.items[0].type == ActivityType::DeletionRequested);
    q.after = second.next;
    auto third = take(reader.auditEvents(q));
    BOOST_REQUIRE(!third.next && third.items.size() == 1);
    BOOST_CHECK(third.items.front().position.at == f.now());
}
// 单次慢语句触发墙钟上限。离开回调后复用原快照与原连接。
BOOST_AUTO_TEST_CASE(elapsed_limit_releases_handler_and_connection) {
    Fixture f(true);
    bool active = false;
    auto read = take(makeSqliteReadSnapshot(*f.db, active, bootstrapBudget));
    auto& reader = dynamic_cast<ActivityReader&>(*read);
    auto delay = [](unsigned, void*, void*, void*) {
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
        return 0;
    };
    sqlite3_trace_v2(f.db->handle(), SQLITE_TRACE_STMT, delay, nullptr);
    QueryBudget budget;
    budget.elapsed = std::chrono::milliseconds(1);
    auto over = reader.storageComposition(f.now(), budget);
    sqlite3_trace_v2(f.db->handle(), 0, nullptr, nullptr);
    BOOST_REQUIRE(!over);
    BOOST_CHECK(over.error().code == ErrorCode::QueryLimitExceeded);
    BOOST_CHECK(reader.storageComposition(f.now(), {}));
    read.reset();
    BOOST_CHECK(!active && !f.db->inTransaction());
    BOOST_REQUIRE(f.db->beginWrite());
    BOOST_REQUIRE(f.db->rollback());
}
}  // namespace
}  // namespace anof::infrastructure::sqlite::testing
