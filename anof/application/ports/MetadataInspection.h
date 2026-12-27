// 为离线检查提供按页读取元数据证据、账本与修复约束的视图。

#pragma once
#include <anof/application/ports/OfflineInstanceAccess.h>
#include <anof/domain/drive/NodeAccounting.h>
#include <anof/domain/transfer/Storage.h>
#include <anof/domain/transfer/Upload.h>

namespace anof {
/// 索引只在一个reader寿命内有效；不是SQL游标或未经验证的where表达式。
using InspectionPosition = Quantity<struct InspectionPositionTag>;

/// 将被检查的对象与当前引用信息一起交付。
struct InspectedObject {
    BlobRecord record;
    bool nodeReference;
    bool uploadReference;
};

/// 用于核验检查来源的实例身份和格式信息。
struct InspectionIdentity {
    std::optional<InstanceId> instance;
    std::optional<std::int64_t> schemaVersion, formatVersion;
    std::optional<ContentBinding> content{};
};

/// 对比持久账目与按资源重新汇总的用量。
struct AccountingFacts {
    StorageSnapshot recordedStorage;
    ByteCount provenRetained, provenReserved;
    NodeAccounting recordedNodes, provenNodes;
    std::optional<Sha256> provenLedger;  // 完整逻辑/物理/节点账本事实的确定性摘要，供计划绑定。
    bool complete;                       // false不得用于RecomputeAccounting，损坏行同时通过findings报告。
};

/// 从同一检查视图分批读取元数据，供离线检查核对引用和账本。
/// 每个getter（含缓存读取）先校验本次上下文；绑定创建时operationId，阶段为Inspect。
/// 取消/错误ID不新增数据库损坏finding，不消费分页位置。返回后解除progress callback。
class MetadataInspectionReader {
public:
    virtual ~MetadataInspectionReader() = default;

    /// 读取检查来源能够证明的身份与版本，缺失字段不能按当前版本补齐。
    virtual MaintenanceResult<InspectionIdentity> identity(const MaintenanceContext&) = 0;

    /// 分页交付检查问题，避免将全部明细驻留内存。
    virtual MaintenanceResult<Page<MaintenanceFinding, InspectionPosition>> findings(
        const MaintenanceContext&, PageSize, std::optional<InspectionPosition>) = 0;

    /// 连同引用情况分页读取对象，供核对文件与账目。
    virtual MaintenanceResult<Page<InspectedObject, BlobId>> objects(const MaintenanceContext&, PageSize, std::optional<BlobId>) = 0;

    /// 分页取得隔离区账目，供与目录内容核对。
    virtual MaintenanceResult<Page<QuarantineEntry, QuarantineId>> quarantine(const MaintenanceContext&, PageSize, std::optional<QuarantineId>) = 0;

    /// 分页读取上传检查所需的持久状态。
    virtual MaintenanceResult<Page<Upload, UploadId>> uploads(const MaintenanceContext&, PageSize, std::optional<UploadId>) = 0;

    /// 逐页读取维护运行记录以定位未完成动作。
    virtual MaintenanceResult<Page<MaintenanceRun, MaintenanceRunId>> runs(const MaintenanceContext&, PageSize, std::optional<MaintenanceRunId>) = 0;

    /// 对照记录值与可重新证明的用量，事实不完整时不能用来重算。
    virtual MaintenanceResult<AccountingFacts> accounting(const MaintenanceContext&) = 0;

    /// 计算计划依赖的不变量摘要，供执行前判断现场是否发生变化。
    virtual MaintenanceResult<Sha256> repairInvariant(const MaintenanceContext&, const MaintenancePlan&) = 0;

    /// 读取本轮检查汇总，明细通过独立分页接口取得。
    virtual MaintenanceResult<MaintenanceReport> summary(const MaintenanceContext&) = 0;
};

/// 打开离线检查视图，供报告和修复计划读取同一来源。
class MetadataInspection {
public:
    virtual ~MetadataInspection() = default;

    /// 专用损坏容忍读取；不经业务opener；只允许在capture副本恢复SQLite，不修业务数据。
    /// reader同线程销毁，先于capture释放；返回finding可描述无法构造正常模型的行。
    virtual MaintenanceResult<std::unique_ptr<MetadataInspectionReader>> open(
        const MaintenanceContext&, const InspectionCapture&) = 0;
};
}  // namespace anof
