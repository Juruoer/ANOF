// 为停机备份和新目录恢复提供携带来源与目标的操作入口。

#pragma once
#include <anof/application/maintenance/Fsck.h>
#include <anof/application/ports/MetadataSnapshot.h>
namespace anof {
/// 指定停机备份的实例、输出与工作目录，明确是否排除隔离对象。
struct BackupRequest {
    std::filesystem::path root, output, workDirectory;
    bool excludeQuarantine = false;
};

/// 指定备份来源、新实例目录和恢复后使用的配置。
struct RestoreRequest {
    std::filesystem::path backup, root;
    InstanceConfiguration configuration;
    std::filesystem::path workDirectory{};
};

/// 提供生成的备份清单及其产物位置。
struct BackupResult {
    BackupManifest manifest;
    std::filesystem::path artifact;
};

/// 提供恢复后的实例标识及产物路径。
struct RestoreResult {
    InstanceId instance;
    std::filesystem::path artifact;
};

/// 将停机实例备份到新目录，或从备份恢复到新的实例目录。
/// 保持源稳定，在副本上整理元数据并校验内容。只有完成校验的目标才能发布。
class BackupService {
public:
    BackupService(OfflineInstanceAccess&, MetadataInspection&, MetadataSnapshot&, MaintenanceFileStore&,
                  InstanceConfigurationLoader&, MaintenanceIdGenerator&, Clock&, FsckService&);

    /// 借用已持锁的来源。只在副本上清除未完成传输，隔离项须由调用者显式同意排除。
    MaintenanceResult<BackupResult> backup(const MaintenanceContext&, MaintenanceSource&, const BackupRequest&);

    /// 要求新的目标目录与匹配的内容保护配置。失败时检查返回的暂存位置和发布结果再决定如何处理。
    MaintenanceResult<RestoreResult> restore(const MaintenanceContext&, const RestoreRequest&);

private:
    OfflineInstanceAccess& access_;
    MetadataInspection& inspection_;
    MetadataSnapshot& snapshot_;
    MaintenanceFileStore& files_;
    InstanceConfigurationLoader& configuration_;
    MaintenanceIdGenerator& ids_;
    Clock& clock_;
    FsckService& fsck_;
};
}  // namespace anof
