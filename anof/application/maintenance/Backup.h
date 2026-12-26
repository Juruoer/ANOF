#pragma once
#include <anof/application/maintenance/Fsck.h>
#include <anof/application/ports/MetadataSnapshot.h>
namespace anof {
struct BackupRequest {
    std::filesystem::path root, output, workDirectory;
    bool excludeQuarantine = false;
};
struct RestoreRequest {
    std::filesystem::path backup, root;
    InstanceConfiguration configuration;
    std::filesystem::path workDirectory{};
};
struct BackupResult {
    BackupManifest manifest;
    std::filesystem::path artifact;
};
struct RestoreResult {
    InstanceId instance;
    std::filesystem::path artifact;
};
class BackupService {
public:
    BackupService(OfflineInstanceAccess&, MetadataInspection&, MetadataSnapshot&, MaintenanceFileStore&,
                  InstanceConfigurationLoader&, MaintenanceIdGenerator&, Clock&, FsckService&);
    MaintenanceResult<BackupResult> backup(const MaintenanceContext&, MaintenanceSource&, const BackupRequest&);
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
