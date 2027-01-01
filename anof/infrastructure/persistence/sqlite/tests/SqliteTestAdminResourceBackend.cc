#include <anof/infrastructure/persistence/sqlite/SqliteMetadataStore.h>
#include <anof/infrastructure/persistence/sqlite/SqliteValue.h>
#include <anof/infrastructure/persistence/sqlite/internal/UserLimit.h>
#include <anof/infrastructure/persistence/sqlite/tests/BootstrapFixture.h>
#include <anof/infrastructure/persistence/sqlite/tests/SqliteFaultVfs.h>
#include <anof/infrastructure/persistence/sqlite/tests/SqliteTestStore.h>
#include <sqlite3.h>
#include <tests/persistence_contract/TestAdminResourceBackend.h>

#include <atomic>
#include <cstdlib>
#include <future>

namespace anof::testing {
namespace {
using namespace infrastructure::sqlite;
using infrastructure::sqlite::testing::bootstrapBudget;
using infrastructure::sqlite::testing::bootstrapId;
using infrastructure::sqlite::testing::bootstrapSeed;

template <class T>
T take(Result<T> result) {
    BOOST_REQUIRE(result);
    return std::move(result).value();
}

/// 固定设置初始版本并允许在单次审计时注入失败。
class Backend final : public TestAdminResourceBackend {
public:
    explicit Backend(Revision revision = {}) {
        char pattern[] = "/tmp/anof-admin-resource-XXXXXX";
        auto root = ::mkdtemp(pattern);
        BOOST_REQUIRE(root);
        path = std::filesystem::path(root) / "metadata.sqlite3";
        auto db = take(SqliteConnection::open(path, {}, SqliteOpenMode::Create));
        BOOST_REQUIRE(createSqliteSchema(*db));
        infrastructure::sqlite::testing::seedBootstrappedTestDatabase(path, *db);
        BOOST_REQUIRE(db->execute("UPDATE instance_settings SET revision=" + std::to_string(revision.value())));
    }

    ~Backend() override {
        std::error_code error;
        std::filesystem::remove_all(path.parent_path(), error);
    }

    UserId administrator() const override { return bootstrapId<UserId>(2); }

    /// 在新连接注册本后端的故障钩子，后端须覆盖连接寿命。
    std::unique_ptr<MetadataStore> connect() override {
        auto db = take(SqliteConnection::open(path, {}, SqliteOpenMode::Inspect));
        BOOST_REQUIRE(verifySqliteSchema(*db));
        // 故障只消耗一次，即使触发器所在事务回滚也不会重新生效。
        auto consume = [](sqlite3_context* context, int, sqlite3_value**) {
            auto* flag = static_cast<std::atomic<bool>*>(sqlite3_user_data(context));
            sqlite3_result_int(context, flag->exchange(false));
        };
        BOOST_REQUIRE_EQUAL(sqlite3_create_function(db->handle(), "fail_audit", 0, SQLITE_UTF8 | SQLITE_INNOCUOUS,
                                                    &failAudit_, consume, nullptr, nullptr),
                            SQLITE_OK);
        BOOST_REQUIRE(db->execute(
            "CREATE TEMP TRIGGER reject_defaults BEFORE INSERT ON identity_audit_events "
            "WHEN NEW.action='quota_defaults_changed' AND fail_audit() "
            "BEGIN SELECT RAISE(ABORT,'audit fault'); END"));
        return std::make_unique<infrastructure::sqlite::detail::MetadataStoreImpl>(std::move(db), bootstrapBudget);
    }

    /// 只让下一次默认额度审计失败，事务回滚不重置触发次数。
    void failNextQuotaDefaultsAudit() override { failAudit_ = true; }

    /// 用独立读取结果核对完整的额度事件。
    std::vector<IdentityEvent> quotaDefaultsAudit() override {
        auto db = take(SqliteConnection::open(path));
        auto q = take(SqliteStatement::prepare(*db,
                                               "SELECT request_id,occurred_at,actor_id,instance_id,old_bytes,old_nodes,new_bytes,new_nodes,old_public_bytes,old_public_nodes,new_public_bytes,new_public_nodes FROM identity_audit_events "
                                               "WHERE action='quota_defaults_changed' ORDER BY sequence"));
        std::vector<IdentityEvent> events;
        while (take(q->step())) {
            auto quota = [&](int i) { return QuotaDelta{ take(readQuantity<ByteCount>(*q, i)), take(readQuantity<NodeCount>(*q, i + 1)) }; };
            auto limits = SettingChange<QuotaDefaults>{ take(QuotaDefaults::from(quota(4), quota(8))), take(QuotaDefaults::from(quota(6), quota(10))) };
            events.push_back({ take(readId<RequestId>(*q, 0)), take(readTime(*q, 1)),
                               QuotaDefaultsChanged{ take(readId<UserId>(*q, 2)), take(readId<InstanceId>(*q, 3)), limits } });
        }
        return events;
    }

    /// 通过离线事务修改与默认额度共用版本的用户数上限。
    Result<void> setOfflineUserLimit(UserLimit limit) override {
        auto db = SqliteConnection::open(path);
        if (!db) return db.error();
        const std::atomic<bool> cancelled{ false };
        MaintenanceContext call{ bootstrapId<OperationId>(13), cancelled };
        auto result = infrastructure::sqlite::detail::userLimitTransaction(*db.value(), bootstrapBudget, call, limit);
        if (!result) return ErrorCode::InternalError;
        return {};
    }

    std::filesystem::path path;

private:
    std::atomic<bool> failAudit_{ false };
};
}  // namespace

std::unique_ptr<TestAdminResourceBackend> makeTestAdminResourceBackend(Revision initialRevision) {
    return std::make_unique<Backend>(initialRevision);
}

// 当前结构应通过校验，审计关联到错误目标时拒绝写入。
BOOST_AUTO_TEST_CASE(current_schema_opens_and_rejects_wrong_audit_targets) {
    Backend backend;
    BOOST_REQUIRE(openSqliteMetadataStore(backend.path, { bootstrapBudget, {} }));
    auto db = take(SqliteConnection::open(backend.path));
    const auto seed = bootstrapSeed();
    const auto actor = "'" + seed.adminUserId.toString() + "'";
    const auto instance = "'" + seed.identity.instanceId.toString() + "'";
    const auto space = "'" + seed.publicSpaceId.toString() + "'";
    const std::string insert =
        "INSERT INTO identity_audit_events(old_bytes,old_nodes,new_bytes,new_nodes,old_public_bytes,old_public_nodes,new_public_bytes,new_public_nodes,request_id,occurred_at,action,actor_id,instance_id,"
        "subject_user_id,invite_id,space_id,user_id,quota_scope) VALUES(1024,10,2048,20,1024,10,1024,10,'" +
        seed.requestId.toString() + "',123,'quota_defaults_changed',";
    const std::string empty = ",NULL,NULL,NULL,NULL,NULL)";
    const auto targets = actor + "," + instance;
    for (const auto& fields : { "NULL," + instance + empty, actor + ",NULL" + empty,
                                targets + "," + actor + ",NULL,NULL,NULL,NULL)",
                                targets + ",NULL," + actor + ",NULL,NULL,NULL)",
                                targets + ",NULL,NULL," + space + ",NULL,NULL)",
                                targets + ",NULL,NULL,NULL," + actor + ",NULL)",
                                targets + ",NULL,NULL,NULL,NULL,'space')" }) {
        BOOST_REQUIRE(!db->execute(insert + fields));
        BOOST_CHECK_EQUAL(db->diagnostic().extendedCode, SQLITE_CONSTRAINT_CHECK);
    }
    BOOST_REQUIRE(db->execute(insert + targets + empty));
    db.reset();
    BOOST_CHECK_EQUAL(backend.quotaDefaultsAudit().size(), 1U);
}

// 设置单例缺失不能被归为调用者版本过时。
BOOST_AUTO_TEST_CASE(missing_settings_is_not_a_stale_tag) {
    Backend backend;
    auto db = take(SqliteConnection::open(backend.path));
    BOOST_REQUIRE(db->execute("DELETE FROM identity_audit_events; DELETE FROM content_binding; DELETE FROM instance_settings"));
    auto store = backend.connect();
    auto tx = take(store->beginWrite());
    auto seed = bootstrapSeed();
    auto value = take(QuotaDefaults::from(seed.quotas.privateSpace, seed.quotas.contribution));
    auto result = tx->settings().replaceQuotaDefaults({ seed.identity.instanceId, {} }, value);
    BOOST_REQUIRE(!result);
    BOOST_CHECK(result.error().code == ErrorCode::IntegrityError);
    BOOST_CHECK(!tx->commit());
}

// 日志同步故障后重新打开，同时核对两组默认值和审计。
BOOST_AUTO_TEST_CASE(wal_sync_failure_requires_reopening_to_resolve_defaults_and_audit_together) {
    using infrastructure::sqlite::testing::SqliteFaultVfs;
    SqliteFaultVfs vfs;
    Backend backend;
    const auto seed = bootstrapSeed();
    const auto initial = take(QuotaDefaults::from(seed.quotas.privateSpace, seed.quotas.contribution));
    const auto next = take(QuotaDefaults::from({ ByteCount{}, NodeCount::from(1).value() }, seed.quotas.contribution));
    {
        auto store = backend.connect();
        auto tx = take(store->beginWrite());
        const auto instance = seed.identity.instanceId;
        BOOST_REQUIRE(take(tx->settings().replaceQuotaDefaults({ instance, {} }, next)).changed);
        BOOST_REQUIRE(tx->identityAudit().append(
            { seed.requestId, seed.createdAt, QuotaDefaultsChanged{ seed.adminUserId, instance, { initial, next } } }));
        vfs.arm(SqliteFaultVfs::Failure::WalSync);
        auto result = tx->commit();
        BOOST_REQUIRE(vfs.triggered() && !result);
        BOOST_CHECK(result.error().code == ErrorCode::CommitOutcomeUnknown);
    }
    auto events = backend.quotaDefaultsAudit();
    BOOST_REQUIRE_LE(events.size(), 1U);
    auto store = backend.connect();
    auto read = take(store->beginRead());
    auto settings = take(read->settings().get());
    BOOST_REQUIRE(settings);
    auto saved = take(quotaDefaultsView(*settings));
    BOOST_CHECK_EQUAL(saved.tag.revision.value(), events.empty() ? 1 : 2);
    BOOST_CHECK(saved.value == (events.empty() ? initial : next));
}

// 并发设置请求只能提交一整组匹配的额度及其事件。
BOOST_AUTO_TEST_CASE(concurrent_writers_commit_one_complete_pair_and_its_audit) {
    Backend backend;
    const auto seed = bootstrapSeed();
    const QuotaDefaultsTag expected{ seed.identity.instanceId, {} };
    auto quota = [](int n) { return QuotaDelta{ ByteCount::from(n * 100).value(), NodeCount::from(n).value() }; };
    const auto left = take(QuotaDefaults::from(quota(2), quota(3)));
    const auto right = take(QuotaDefaults::from(quota(4), quota(5)));
    // 两条连接都打开后才同时争用写锁，等待发生在事务外。
    std::promise<void> ready[2];
    auto compete = [&](unsigned slot, QuotaDefaults value, RequestId request) -> Result<void> {
        auto store = infrastructure::sqlite::testing::openTestMetadataStore(backend.path, { 3000 });
        ready[slot].set_value();
        if (!store) return store.error();
        if (ready[1 - slot].get_future().wait_for(std::chrono::seconds(5)) != std::future_status::ready)
            return ErrorCode::InternalError;
        auto tx = store.value()->beginWrite();
        if (!tx) return tx.error();
        auto result = tx.value()->settings().replaceQuotaDefaults(expected, value);
        if (!result) return result.error();
        if (!result.value().changed) return ErrorCode::InternalError;
        auto audit = tx.value()->identityAudit().append(
            { request, seed.createdAt, QuotaDefaultsChanged{ seed.adminUserId, expected.instance, { take(QuotaDefaults::from(seed.quotas.privateSpace, seed.quotas.contribution)), value } } });
        if (!audit) return audit.error();
        return tx.value()->commit();
    };
    auto first = std::async(std::launch::async, compete, 0U, left, bootstrapId<RequestId>(8));
    auto second = std::async(std::launch::async, compete, 1U, right, bootstrapId<RequestId>(9));
    auto a = first.get();
    auto b = second.get();
    BOOST_REQUIRE(a.hasValue() != b.hasValue());
    BOOST_CHECK((a ? b : a).error().code == ErrorCode::PreconditionFailed);
    auto events = backend.quotaDefaultsAudit();
    BOOST_REQUIRE_EQUAL(events.size(), 1U);
    BOOST_CHECK(events.front().requestId == bootstrapId<RequestId>(a ? 8 : 9));
    auto store = backend.connect();
    auto read = take(store->beginRead());
    auto settings = take(read->settings().get());
    BOOST_REQUIRE(settings);
    auto saved = take(quotaDefaultsView(*settings));
    BOOST_CHECK_EQUAL(saved.tag.revision.value(), 2);
    BOOST_CHECK(saved.value == (a ? left : right));
    const auto& limits = std::get<QuotaDefaultsChanged>(events.front().action).limits;
    BOOST_CHECK(limits.before == take(QuotaDefaults::from(seed.quotas.privateSpace, seed.quotas.contribution)));
    BOOST_CHECK(limits.after == saved.value);
}
}  // namespace anof::testing
