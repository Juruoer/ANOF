#include <anof/infrastructure/persistence/sqlite/SqliteIdentitySql.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransferPolicy.h>
#include <anof/infrastructure/persistence/sqlite/SqliteValue.h>

namespace anof::infrastructure::sqlite {
namespace {
/// 区分账户双向并发、实例默认速率和账户速率对应的持久类型。
enum Kind { UploadCount,
            Defaults,
            Rates,
            DownloadCount };
/// 空值表示继承，必须保留显式设置的零速率值。
using Number = std::optional<std::int64_t>;
/// 保存方向值和共享版本，字段含义由策略类别确定。
struct Row {
    Number up;
    Number down;
    Revision revision;
};
/// 将继承映射为数据库空值，显式零保持为整数。
detail::Parameter bind(Number n) { return n ? detail::Parameter(*n) : detail::Parameter(nullptr); }
/// 提取领域数量的底层整数，保留缺失状态。
template <class Q>
Number number(std::optional<Q> n) { return n ? Number(n->value()) : std::nullopt; }
/// 按目标数量类型校验非空列，不能把损坏值当作继承。
template <class Q>
Result<std::optional<Q>> quantity(Number n) {
    if (!n) return std::optional<Q>{};
    auto parsed = Q::from(*n);
    if (!parsed) return ErrorCode::IntegrityError;
    return std::optional<Q>(parsed.value());
}
/// 区分数据库空值和无法读取的整数。
Result<Number> nullable(SqliteStatement& s, int col) {
    auto nil = s.isNull(col);
    if (!nil) return nil.error();
    if (nil.value()) return Number{};
    auto n = s.integer(col);
    if (!n) return n.error();
    return Number(n.value());
}
/// 从有效用户及策略行恢复当前值，允许从未设置过覆盖。
Result<Row> read(SqliteTransactionContext& c, Kind kind, std::optional<UserId> user) {
    // 用户策略只属于在册原 ID。缺策略行的有效用户与不存在的用户分别处理。
    auto q = detail::query(c,
                           "SELECT p.up,p.down,p.revision FROM (SELECT 1) LEFT JOIN transfer_policy p "
                           "ON p.kind=?1 AND p.user_id IS ?2 WHERE ?2 IS NULL OR EXISTS(SELECT 1 FROM users WHERE id=?2 AND lifecycle=0)",
                           { kind, user ? detail::Parameter(user->toString()) : detail::Parameter(nullptr) });
    if (!q) return q.error();
    auto row = q.value()->step();
    if (!row) return c.fail(row.error());
    if (!row.value()) return c.fail(ErrorCode::NotFound);
    auto missing = q.value()->isNull(2);
    if (!missing) return c.fail(missing.error());
    if (missing.value()) return Row{};
    auto up = nullable(*q.value(), 0);
    auto down = nullable(*q.value(), 1);
    auto revision = readQuantity<Revision>(*q.value(), 2);
    if (!up || !down || !revision) return c.fail(ErrorCode::IntegrityError);
    return Row{ up.value(), down.value(), revision.value() };
}
/// 先核对版本再处理同值和实际变更，变更与前后值审计一并提交。
Result<Row> change(SqliteTransactionContext& c, Kind kind, std::optional<UserId> user, Revision expected,
                   Number up, Number down, PolicyChangeActor actor) {
    auto old = read(c, kind, user);
    if (!old) return old.error();
    // 覆盖被清除后仍保留版本。先比较版本，防止旧请求把一次新的清除误判为从未设置。
    if (old.value().revision != expected) return c.fail(ErrorCode::PreconditionFailed);
    if (old.value().up == up && old.value().down == down) return old;
    auto next = expected.add(1);
    if (!next) return c.fail(ErrorCode::IntegrityError);
    const auto id = user ? user->toString() : std::string{};
    const auto target = user ? detail::Parameter(id) : detail::Parameter(nullptr);
    auto stored = detail::one(c, detail::write(c,
                                               "INSERT INTO transfer_policy(kind,user_id,up,down,revision) VALUES(?1,?2,?3,?4,?5) ON CONFLICT DO UPDATE "
                                               "SET up=excluded.up,down=excluded.down,revision=excluded.revision WHERE transfer_policy.revision=?6",
                                               { kind, target, bind(up), bind(down), next.value().value(), expected.value() }));
    if (!stored) return stored.error();
    auto audit = detail::one(c, detail::write(c,
                                              "INSERT INTO transfer_policy_audit_events(request_id,occurred_at,actor_id,kind,user_id,old_up,old_down,new_up,new_down,old_revision,new_revision) "
                                              "SELECT ?1,?2,id,?4,?5,?6,?7,?8,?9,?10,?11 FROM users WHERE id=?3 AND lifecycle=0 AND role=1 AND enabled=1",
                                              { actor.request.toString(), actor.observedAt.time_since_epoch().count(), actor.administrator.toString(), kind, target,
                                                bind(old.value().up), bind(old.value().down), bind(up), bind(down), expected.value(), next.value().value() }));
    if (!audit) return audit.error();
    return Row{ up, down, next.value() };
}
/// 按并发类型解释对应方向的限制。
Result<UploadLimitSetting> asCount(Result<Row> row, bool download = false) {
    if (!row) return row.error();
    auto value = quantity<TransferCount>(download ? row.value().down : row.value().up);
    if (!value || (download ? row.value().up : row.value().down)) return ErrorCode::IntegrityError;
    return UploadLimitSetting{ value.value(), row.value().revision };
}
/// 同时恢复两个方向的可选速率与版本。
Result<RateSetting> asRates(Result<Row> row) {
    if (!row) return row.error();
    auto up = quantity<TransferRate>(row.value().up);
    auto down = quantity<TransferRate>(row.value().down);
    if (!up || !down) return ErrorCode::IntegrityError;
    return RateSetting{ { up.value(), down.value() }, row.value().revision };
}
}  // namespace
Result<UploadLimitSetting> SqliteTransferPolicy::uploadLimit(UserId id) { return asCount(read(context_, UploadCount, id)); }
Result<ConcurrencyLimitSetting> SqliteTransferPolicy::downloadLimit(UserId id) {
    return asCount(read(context_, DownloadCount, id), true);
}
Result<ConcurrencyLimitSetting> SqliteTransferPolicy::setDownloadLimit(UserId id, Revision rev,
                                                                       std::optional<TransferCount> value,
                                                                       PolicyChangeActor actor) {
    return asCount(change(context_, DownloadCount, id, rev, {}, number(value), actor), true);
}
Result<RateSetting> SqliteTransferPolicy::instanceRates() { return asRates(read(context_, Defaults, {})); }
Result<RateSetting> SqliteTransferPolicy::userRates(UserId id) { return asRates(read(context_, Rates, id)); }
Result<UploadLimitSetting> SqliteTransferPolicy::setUploadLimit(UserId id, Revision rev, std::optional<TransferCount> value,
                                                                PolicyChangeActor actor) {
    return asCount(change(context_, UploadCount, id, rev, number(value), {}, actor));
}
Result<RateSetting> SqliteTransferPolicy::setInstanceRates(Revision rev, TransferRateOverrides value, PolicyChangeActor actor) {
    return asRates(change(context_, Defaults, {}, rev, number(value.upload), number(value.download), actor));
}
Result<RateSetting> SqliteTransferPolicy::setUserRates(UserId id, Revision rev, TransferRateOverrides value, PolicyChangeActor actor) {
    return asRates(change(context_, Rates, id, rev, number(value.upload), number(value.download), actor));
}
}  // namespace anof::infrastructure::sqlite
