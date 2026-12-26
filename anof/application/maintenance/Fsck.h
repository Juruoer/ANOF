#pragma once
#include <anof/application/ports/MaintenanceDigest.h>
#include <anof/application/ports/MaintenanceFileStore.h>
#include <anof/application/ports/MaintenanceIdGenerator.h>
#include <anof/application/ports/MaintenanceRecovery.h>
#include <anof/application/ports/MetadataInspection.h>
#include <anof/application/ports/MetadataRepair.h>

#include <anof/application/ports/ContentMaintenance.h>
#include <functional>
namespace anof {
// 同步离线用例，不可在HTTP/I/O loop调用；只借用端口，方法退出后不保留context或lease。
struct FsckRequest {
    std::filesystem::path root, workDirectory;
    InspectionMode mode = InspectionMode::Quick;
    bool plan = false;
};
struct FsckResult {
    InspectionIdentity identity;
    MaintenanceFingerprint source;
    MaintenanceReport report;
    std::optional<MaintenancePlan> plan;
};
// 有界逐条输出，最多10000条；失败必须终止，不把未写出的报告称为完整。
using FindingSink = std::function<MaintenanceResult<void>(const MaintenanceFinding&)>;
struct ApplyRepairRequest {
    std::filesystem::path root, workDirectory, originalBackup;
    bool confirm = false;
};
struct ApplyRepairResult {
    MaintenanceRunId run;
    bool alreadyCompleted;
    FsckResult verification;
};
struct InspectionTools {
    std::function<Result<std::unique_ptr<MaintenanceFileStore>>(ContentReader&)> captureFiles;
    std::function<Result<Sha256>(const MaintenanceContext&, ContentReader&, const ContentCheckpoint&)> versionDigest;
    std::function<Result<Sha256>(const TruncateUnconfirmedTail&)> tailPostcondition;
};
// 持有现有源锁。为按路径顺序加锁而重取源锁时，先复核配置和外部密钥。
struct MaintenanceSource {
    std::unique_ptr<InstanceLease> lease;
    std::function<void(const InstanceLease&)> revalidate;
    std::unique_ptr<MaintenanceDestination> lockDestination(
        const MaintenanceContext&, OfflineInstanceAccess&, const std::filesystem::path& target);
};
class FsckService {
public:
    FsckService(OfflineInstanceAccess&, MetadataInspection&, MaintenanceFileStore&, MetadataRepair&,
                MaintenanceRecovery&, MaintenanceDigest&, MaintenanceIdGenerator&, Clock&, InspectionTools);
    MaintenanceResult<FsckResult> inspect(const MaintenanceContext&, const FsckRequest&, const FindingSink& = {});
    MaintenanceResult<ApplyRepairResult> apply(const MaintenanceContext&, const ApplyRepairRequest&,
                                               const MaintenancePlan&, const FindingSink& = {});

    MaintenanceResult<ApplyRepairResult> applyHeld(const MaintenanceContext&, MaintenanceSource&, const ApplyRepairRequest&,
                                                  const MaintenancePlan&, const FindingSink&);
    MaintenanceResult<FsckResult> inspectHeld(const MaintenanceContext&, const InstanceLease&, const FsckRequest&,
                                              const FindingSink&);
private:
    friend class BackupService;
    OfflineInstanceAccess& access_;
    MetadataInspection& inspection_;
    MaintenanceFileStore& files_;
    MetadataRepair& repair_;
    MaintenanceRecovery& recovery_;
    MaintenanceDigest& digest_;
    MaintenanceIdGenerator& ids_;
    Clock& clock_;
    InspectionTools tools_;
};
// 内部确定性编码用于摘要/语义比较，不是外部JSON解码，也不包含密码/路径/SQL。
std::string maintenanceActionBytes(const MaintenanceActionPayload&);
std::string maintenancePlanBytes(const MaintenancePlan&);
}  // namespace anof
