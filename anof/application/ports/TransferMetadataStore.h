// 让上传、节点、内容引用与各级额度在同一传输事务内变化。

#pragma once
#include <anof/application/ports/BlobRepository.h>
#include <anof/application/ports/MetadataStore.h>
#include <anof/application/ports/StorageRepository.h>
#include <anof/application/ports/TransferAuditRepository.h>
#include <anof/application/ports/UploadRepository.h>

namespace anof {
/// 描述此次发布要建立的文件节点及其内容关联。
struct NewFile {
    NewDirectory metadata;
    BlobId blobId;
};

/// 将已准备好的内容挂到目录树，写入仍受当前事务约束。
class FileNodeRepository : public NodeRepository {
public:
    /// Blob 必须存在；同空间活动父目录、唯一名称。父 revision 由调用者同事务推进。
    virtual Result<NodeDetails> insertFile(const NewFile&) = 0;
};

/// 在逻辑额度账中管理上传预留，实例物理预留另记。
class ReservationQuotaRepository : public QuotaRepository {
public:
    /// 按计费范围同时占用字节和节点名额。
    virtual Result<void> reserve(const QuotaScope&, QuotaDelta) = 0;

    /// 将已有预留转为正式用量，不重复申请名额。
    virtual Result<void> commitReservation(const QuotaScope&, QuotaDelta) = 0;

    /// 归还指定范围未发布的预留。
    virtual Result<void> releaseReservation(const QuotaScope&, QuotaDelta) = 0;
};

/// 接口隔离：完整继承身份/目录事务，新增能力不是另开连接或另开事务。
/// 同一适配器应实现这些派生接口；不能将两个独立 MetadataStore 的事务拼接。
class TransferReadSnapshot : public MetadataReadSnapshot {
public:
    virtual UploadReader& uploads() = 0;
    virtual BlobReader& blobs() = 0;
    virtual StorageReader& storage() = 0;
};

/// 将任务变更、节点发布、账目与传输审计放入同一提交边界。
class TransferTransaction : public MetadataTransaction {
public:
    virtual FileNodeRepository& nodes() override = 0;
    virtual ReservationQuotaRepository& quotas() override = 0;
    virtual UploadRepository& uploads() = 0;
    virtual BlobRepository& blobs() = 0;
    virtual StorageRepository& storage() = 0;
    virtual TransferAuditRepository& transferAudit() = 0;
};

/// 为传输阶段取得短期元数据访问权，文件句柄独立管理。
class TransferMetadataStore : public MetadataStore {
public:
    virtual ~TransferMetadataStore() = default;

    /// 返回非空；一次只允许一个活动快照/事务；与 MetadataStore 视图共享此限制。
    virtual Result<std::unique_ptr<TransferReadSnapshot>> beginTransferRead() = 0;

    /// 开启上传元数据事务，磁盘同步必须在事务之外完成。
    virtual Result<std::unique_ptr<TransferTransaction>> beginTransferWrite() = 0;
};
}  // namespace anof
