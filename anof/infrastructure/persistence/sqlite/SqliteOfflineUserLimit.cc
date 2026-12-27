#include <anof/infrastructure/persistence/sqlite/SqliteInitializedState.h>
#include <anof/infrastructure/persistence/sqlite/SqliteInstanceFiles.h>
#include <anof/infrastructure/persistence/sqlite/SqliteOfflineUserLimit.h>
#include <anof/infrastructure/persistence/sqlite/SqliteSchema.h>
#include <anof/infrastructure/persistence/sqlite/SqliteSettingsRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteUserRepository.h>
#include <anof/infrastructure/persistence/sqlite/internal/MaintenanceSql.h>
#include <anof/infrastructure/persistence/sqlite/internal/UserLimit.h>

namespace anof::infrastructure::sqlite {
MaintenanceResult<UserLimitChange> detail::userLimitTransaction(SqliteConnection& db, PasswordHashLimits limits,
                                                                const MaintenanceContext& call, std::optional<UserLimit> requested) {
    const auto stage = MaintenanceStage::Verify;
    auto valid = validateMaintenanceCall(call, call.operationId, stage);
    if (!valid) return valid.error();
    bool active = false;
    SqliteTransactionContext tx(db, active);
    auto begun = requested ? tx.begin() : tx.beginRead();
    if (!begun) return maintenance::failure(call, begun.error().code, stage);
    auto settings = SqliteSettingsRepository(tx).get();
    if (!settings) return maintenance::failure(call, settings.error().code, stage);
    if (!settings.value()) return maintenance::failure(call, ErrorCode::IntegrityError, stage);
    auto occupied = SqliteUserRepository(tx, limits).countUsers();
    if (!occupied) return maintenance::failure(call, occupied.error().code, stage);
    const auto previous = settings.value()->maxUsers;
    if (requested && requested->value() < occupied.value().value())
        return MaintenanceFailure{ MaintenanceError::UserLimitBelowOccupancy,
                                   stage,
                                   call.operationId,
                                   MaintenanceOutcome::NotStarted,
                                   MaintenanceReportStatus::Incomplete,
                                   {},
                                   {} };
    // 同值也要先核对当前占用，但无需推进共享设置版本或追加审计。
    if (!requested || *requested == previous) return UserLimitChange{ { previous, occupied.value() }, false };
    auto revision = settings.value()->revision.add(1);
    if (!revision) return maintenance::failure(call, ErrorCode::IntegrityError, stage);
    auto written = detail::one(tx, detail::write(tx, "UPDATE instance_settings SET max_users=?1,revision=?2 WHERE singleton=1 AND revision=?3",
                                                 { requested->value(), revision.value().value(), settings.value()->revision.value() }));
    if (!written) return maintenance::failure(call, written.error().code, stage);
    auto now = std::chrono::floor<std::chrono::microseconds>(std::chrono::system_clock::now());
    auto audit = detail::one(
        tx,
        detail::write(
            tx,
            "INSERT INTO user_limit_audit_events(operation_id,actor,old_limit,new_limit,occurred_at) VALUES(?1,'local_operator',?2,?3,?4)",
            { call.operationId.toString(), previous.value(), requested->value(), now.time_since_epoch().count() }));
    if (!audit) return maintenance::failure(call, audit.error().code, stage);
    valid = validateMaintenanceCall(call, call.operationId, stage);
    if (!valid) return valid.error();
    auto commit = tx.commit();
    if (!commit) return maintenance::failure(call, commit.error().code, stage);
    return UserLimitChange{ { *requested, occupied.value() }, true };
}

namespace {
/// 离线查询或修改实例用户上限。每次调用都从传入租约打开并验证连接，不跨操作保留事务。
class Limits final : public OfflineUserLimit {
public:
    Limits(SqliteMaintenanceOptions options, const ContentProtection* keys) : options_(options), keys_(keys) {}
    MaintenanceResult<UserLimitSnapshot> read(const MaintenanceContext& call, const InstanceLease& lease) override {
        auto result = run(call, lease, {});
        if (!result) return result.error();
        return result.value().current;
    }
    MaintenanceResult<UserLimitChange> set(const MaintenanceContext& call, const InstanceLease& lease, UserLimit limit) override {
        return run(call, lease, limit);
    }

private:
    /// 查询实例占用及上限，或按给定值修改上限。修改与审计共同提交。
    MaintenanceResult<UserLimitChange> run(const MaintenanceContext& call, const InstanceLease& lease, std::optional<UserLimit> limit) {
        const auto stage = MaintenanceStage::Verify;
        auto valid = validateMaintenanceCall(call, call.operationId, stage);
        if (!valid) return valid.error();
        if (keys_) {
            auto db = detail::openVerifiedContentConnection(lease, *keys_, options_);
            if (!db) return maintenance::failure(call, db.error().code, stage);
            return detail::userLimitTransaction(*db.value(), options_.passwordHashLimits, call, limit);
        }
        auto db = detail::openVerifiedInstance(lease, options_);
        if (!db && db.error().code == InitError::UnsupportedFormat)
            return MaintenanceFailure{ MaintenanceError::UnsupportedFormat,
                                       stage,
                                       call.operationId,
                                       MaintenanceOutcome::NotStarted,
                                       MaintenanceReportStatus::Incomplete,
                                       {},
                                       {} };
        if (!db) return maintenance::failure(call, detail::maintenanceError(db.error().code).code, stage);
        return detail::userLimitTransaction(*db.value()->connection, options_.passwordHashLimits, call, limit);
    }
    SqliteMaintenanceOptions options_;
    const ContentProtection* keys_;
};
/// 校验静态选项，密钥由调用方保持到适配器释放。
Result<std::unique_ptr<OfflineUserLimit>> makeLimits(const SqliteMaintenanceOptions& options, const ContentProtection* keys) {
    if (!detail::validPasswordLimits(options.passwordHashLimits) || options.connection.busyTimeoutMs < 0 ||
        options.connection.busyTimeoutMs > 5000)
        return ErrorCode::InvalidArgument;
    try {
        return std::unique_ptr<OfflineUserLimit>(new Limits(options, keys));
    } catch (const std::bad_alloc&) {
        return ErrorCode::InternalError;
    }
}
}  // namespace
Result<std::unique_ptr<OfflineUserLimit>> makeSqliteOfflineUserLimit(const ContentProtection& keys, const SqliteMaintenanceOptions& options) {
    return makeLimits(options, &keys);
}
Result<std::unique_ptr<OfflineUserLimit>> makeSqliteOfflineUserLimit(const SqliteMaintenanceOptions& options) {
    return makeLimits(options, nullptr);
}
}  // namespace anof::infrastructure::sqlite
