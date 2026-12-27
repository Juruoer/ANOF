// 定义离线检查、修复计划生成和执行所借用的资源及结果。

#pragma once
#include <anof/application/ports/ContentMaintenance.h>
#include <anof/application/ports/MaintenanceDigest.h>
#include <anof/application/ports/MaintenanceFileStore.h>
#include <anof/application/ports/MaintenanceIdGenerator.h>
#include <anof/application/ports/MaintenanceRecovery.h>
#include <anof/application/ports/MetadataInspection.h>
#include <anof/application/ports/MetadataRepair.h>

#include <functional>
namespace anof {
/// 指定离线检查的实例、工作目录和检查模式。plan 决定是否同时生成修复计划。
struct FsckRequest {
    std::filesystem::path root, workDirectory;
    InspectionMode mode = InspectionMode::Quick;
    bool plan = false;
};

/// 将检查结果与来源指纹一起交付，可选计划只适用于对应来源。
struct FsckResult {
    InspectionIdentity identity;
    MaintenanceFingerprint source;
    MaintenanceReport report;
    std::optional<MaintenancePlan> plan;
};

/// 有界逐条输出，最多10000条；失败必须终止，不把未写出的报告称为完整。
using FindingSink = std::function<MaintenanceResult<void>(const MaintenanceFinding&)>;

/// 指定修复目标、原始备份及显式确认，不能只凭计划执行。
struct ApplyRepairRequest {
    std::filesystem::path root, workDirectory, originalBackup;
    bool confirm = false;
};

/// 区分新执行和已完成的修复，并返回复验结果。
struct ApplyRepairResult {
    MaintenanceRunId run;
    bool alreadyCompleted;
    FsckResult verification;
};

/// 由调用方注入内容读取、版本摘要和截尾后置条件的计算方法。
struct InspectionTools {
    std::function<Result<std::unique_ptr<MaintenanceFileStore>>(ContentReader&)> captureFiles;
    std::function<Result<Sha256>(const MaintenanceContext&, ContentReader&, const ContentCheckpoint&)> versionDigest;
    std::function<Result<Sha256>(const TruncateUnconfirmedTail&)> tailPostcondition;
};

/// 管理维护源的访问权，在取得目标锁时负责重新验证来源。
/// 持有现有源锁。为按路径顺序加锁而重取源锁时，先复核配置和外部密钥。
struct MaintenanceSource {
    std::unique_ptr<InstanceLease> lease;
    std::function<void(const InstanceLease&)> revalidate;

    /// 在持有源实例的同时取得目标使用权，避免混淆源和目的地。
    std::unique_ptr<MaintenanceDestination> lockDestination(
        const MaintenanceContext&, OfflineInstanceAccess&, const std::filesystem::path& target);
};

/// 编排离线检查与受限修复。inspect 只报告问题并按需生成计划，apply 负责核对并执行已确认的计划。
/// 在离线维护线程同步调用，不能占用 HTTP 事件循环。只借用端口，方法返回后不保留调用上下文或实例锁。
class FsckService {
public:
    FsckService(OfflineInstanceAccess&, MetadataInspection&, MaintenanceFileStore&, MetadataRepair&,
                MaintenanceRecovery&, MaintenanceDigest&, MaintenanceIdGenerator&, Clock&, InspectionTools);

    /// 取得实例使用权并检查，按请求生成计划，可逐条交付发现。
    MaintenanceResult<FsckResult> inspect(const MaintenanceContext&, const FsckRequest&, const FindingSink& = {});

    /// 核验计划与当前实例后执行允许的修复，再检查实际结果。
    MaintenanceResult<ApplyRepairResult> apply(const MaintenanceContext&, const ApplyRepairRequest&,
                                               const MaintenancePlan&, const FindingSink& = {});

    /// 复用调用方持有的维护源执行计划，期间须一直保留源的独占权。
    MaintenanceResult<ApplyRepairResult> applyHeld(const MaintenanceContext&, MaintenanceSource&, const ApplyRepairRequest&,
                                                   const MaintenancePlan&, const FindingSink&);

    /// 借用已有实例锁进行检查，供备份和恢复在同一独占期内复核。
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

/// 内部确定性编码用于摘要/语义比较，不是外部JSON解码，也不包含密码/路径/SQL。
std::string maintenanceActionBytes(const MaintenanceActionPayload&);

/// 生成计划的稳定字节表示，参与摘要计算。
std::string maintenancePlanBytes(const MaintenancePlan&);
}  // namespace anof
