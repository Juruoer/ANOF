#include <anof/infrastructure/persistence/sqlite/SqliteIdentitySql.h>
#include <anof/infrastructure/persistence/sqlite/tests/DeletionFixture.h>
namespace anof::testing {
namespace {
using namespace infrastructure::sqlite;
/// 持有注销测试实例，每次连接和审计核对都从该实例重新读取。
class Backend final : public TestAccountDeletionBackend {
    infrastructure::sqlite::testing::DeletionFixture fixture_;

public:
    const DeletionFixtureAccounts& accounts() const override { return fixture_.accounts; }
    Result<std::unique_ptr<AccountDeletionStore>> connect() override {
        return openSqliteAccountDeletionStore(fixture_.database(),
                                              { infrastructure::sqlite::testing::bootstrapBudget, {} });
    }
    /// 独立统计注销事件，避免以事务缓存证明提交。
    Result<DeletionAuditCounts> auditCounts(UserId target, RequestId request) override {
        auto db = openSqliteDatabase(fixture_.database());
        if (!db) return db.error();
        bool active = false;
        SqliteTransactionContext context(*db.value(), active);
        auto begin = context.beginRead();
        if (!begin) return begin.error();
        auto q = infrastructure::sqlite::detail::query(
            context,
            "SELECT coalesce(sum(kind=0),0),coalesce(sum(kind=1),0) FROM deletion_audit_events WHERE user_id=?1 AND request_id=?2",
            { target.toString(), request.toString() });
        if (!q) return q.error();
        auto row = q.value()->step();
        if (!row || !row.value()) return ErrorCode::IntegrityError;
        auto a = q.value()->integer(0);
        auto b = q.value()->integer(1);
        if (!a || !b) return ErrorCode::IntegrityError;
        return DeletionAuditCounts{ static_cast<std::size_t>(a.value()), static_cast<std::size_t>(b.value()) };
    }
};
}  // namespace
std::unique_ptr<TestAccountDeletionBackend> makeTestAccountDeletionBackend() { return std::make_unique<Backend>(); }
}  // namespace anof::testing
