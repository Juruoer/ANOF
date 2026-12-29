// 在同一事务中协调子树变更、回收站、内容引用和空间计量。

#pragma once
#include <anof/application/ports/DriveAuditRepository.h>
#include <anof/application/ports/MaintenanceStateReader.h>
#include <anof/application/ports/NodeAccountingRepository.h>
#include <anof/application/ports/TransferMetadataStore.h>
#include <anof/application/ports/TrashRepository.h>
#include <anof/application/ports/TreeRepository.h>
namespace anof {
/// 读取对象引用、待删除状态与回收统计。
class BlobLifecycleReader {
public:
    virtual ~BlobLifecycleReader() = default;

    /// 读取对象的生命周期状态和当前计费。
    virtual Result<std::optional<BlobRecord>> record(BlobId) = 0;

    /// 按失去引用的时间筛选候选，实际标记前仍要复核引用。
    virtual Result<Page<BlobRecord, BlobGcPosition>> gcCandidates(UtcTime, PageSize, std::optional<BlobGcPosition>) = 0;

    /// 分页找出已标记删除但尚未完成回收的对象。
    virtual Result<Page<BlobRecord, BlobId>> deleting(PageSize, std::optional<BlobId>) = 0;

    /// 汇总仍在占用物理空间的回收及异常对象。
    virtual Result<GcStatistics> gcStatistics() = 0;
};

/// 按版本推进对象回收，实际删除文件在事务外进行。
class LifecycleBlobRepository : public BlobRepository, public BlobLifecycleReader {
public:
    /// 复验实际引用；已有无引用时间不可重复刷新，返回权威记录。
    virtual Result<BlobRecord> markUnreferenced(BlobId, Revision, UtcTime) = 0;

    /// owner loop持排他资格；仓储仍复验引用、发布持有、时间和revision。
    virtual Result<BlobRecord> markDeleting(BlobId, Revision, UtcTime) = 0;

    /// 确认文件清理后按版本删除相应元数据。
    virtual Result<void> eraseDeleting(BlobId, Revision) = 0;
};

/// 将文件树变更分摊到对应空间和贡献者的逻辑账目。
class DriveQuotaRepository : public ReservationQuotaRepository {
public:
    /// 永久清除节点时归还对应范围内的已用额度。
    virtual Result<void> releaseUsed(const QuotaScope&, QuotaDelta) = 0;
};

/// 在回收完成后冲减物理保留量。
class DriveStorageRepository : public StorageRepository {
public:
    /// 回收完成后释放对象实际占用的保留量。
    virtual Result<void> releaseRetained(ByteCount) = 0;
};

/// 供目录操作核对与上传任务的关联。
class DriveUploadRepository : public UploadRepository {
public:
    /// 同永久删除事务，批量<=1000；只更新COMPLETED；保留首次证据，generation溢出整体失败。
    /// 时间不早于终态及传入的树事件时间。返回实际首次修改数，不因已删除证据再次递增。
    virtual Result<NodeCount> markResultsDeleted(const std::vector<NodeId>&, UtcTime) = 0;
};

/// 共享目录、回收和对象状态的一致视图。
class DriveReadSnapshot : public TransferReadSnapshot {
public:
    virtual MaintenanceStateReader& maintenanceState() = 0;
    virtual TreeReader& tree() = 0;
    virtual TrashReader& trash() = 0;
    virtual BlobLifecycleReader& blobLifecycle() = 0;
    virtual NodeAccountingReader& nodeAccounting() = 0;
};

/// 绑定目录写入、额度、引用和审计的提交边界。
class DriveTransaction : public TransferTransaction {
public:
    virtual TreeRepository& tree() = 0;
    virtual TrashRepository& trash() = 0;
    virtual LifecycleBlobRepository& blobs() override = 0;
    virtual DriveQuotaRepository& quotas() override = 0;
    virtual DriveStorageRepository& storage() override = 0;
    virtual DriveUploadRepository& uploads() override = 0;
    NodeAccountingRepository& nodeAccounting() override = 0;
    virtual DriveAuditRepository& driveAudit() = 0;
};

/// 为文件树操作与后台回收分别提供读写入口。
class DriveMetadataStore : public TransferMetadataStore {
public:
    /// 与base/transfer视图共用连接和活动事务限制；不允许独立开库拼接。
    virtual Result<std::unique_ptr<DriveReadSnapshot>> beginDriveRead() = 0;

    /// 开启文件树写事务，关联额度、引用和审计必须一并提交。
    virtual Result<std::unique_ptr<DriveTransaction>> beginDriveWrite() = 0;
};
}  // namespace anof
