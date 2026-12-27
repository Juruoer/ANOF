// 声明同步离线维护入口和调用者应提供的操作上下文。

#pragma once
#include <anof/application/maintenance/Backup.h>
#include <anof/application/ports/OfflineUserLimit.h>
#include <anof/domain/identity/Secrets.h>
namespace anof::runtime {
/// 组装离线检查、修复、备份、恢复和管理员维护所需的依赖。
/// 每个离线操作线程独立持有适配器，不与在线执行器或 HTTP 服务共享连接。
class InstanceMaintenance {
public:
    /// 离线检查实例，可逐条交付发现并按请求生成计划。
    MaintenanceResult<FsckResult> inspect(const MaintenanceContext&, const FsckRequest&, const FindingSink& = {});

    /// 核验来源和修复计划后执行，失败时保留已确认的动作结果。
    MaintenanceResult<ApplyRepairResult> apply(const MaintenanceContext&, const ApplyRepairRequest&,
                                               const MaintenancePlan&, const FindingSink& = {});

    /// 持锁生成独立备份，规范化只作用于副本。
    MaintenanceResult<BackupResult> backup(const MaintenanceContext&, const BackupRequest&);

    /// 校验备份后在新目录准备实例，发布前不占用最终路径。
    MaintenanceResult<RestoreResult> restore(const MaintenanceContext&, const RestoreRequest&);

    /// 持锁读取现有实例的配置，不启动在线服务。
    MaintenanceResult<InstanceConfiguration> configuration(const MaintenanceContext&, const std::filesystem::path&);

    /// 省略目标值时只查询，修改时须核对当前占用。
    MaintenanceResult<UserLimitChange> userLimit(const MaintenanceContext&, const std::filesystem::path&,
                                                 std::optional<UserLimit> requested);

    /// 为停机实例重置管理员密码。
    /// 先读取管理员身份，在事务外计算新摘要，再在写入时复核原版本。
    MaintenanceResult<void> resetAdministrator(const MaintenanceContext&, const std::filesystem::path&, const PasswordInput&);

private:
    struct Impl;
};
}  // namespace anof::runtime
