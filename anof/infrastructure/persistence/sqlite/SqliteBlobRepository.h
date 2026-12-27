// 提供对象查询、引用核验和分阶段回收接口。

#pragma once
#include <anof/application/ports/BlobRepository.h>
#include <anof/application/ports/DriveMetadataStore.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransactionContext.h>
namespace anof::infrastructure::sqlite {
/// 查询 Blob 资料和引用，记录从登记到物理回收的各个阶段。
/// 最后一个引用移除后才记录无引用时间。到期后先提交删除意图，再在事务外删文件。
/// 文件处理完成后借用新事务复核版本和阶段，才能删除记录。
class SqliteBlobRepository final : public LifecycleBlobRepository {
public:
    explicit SqliteBlobRepository(SqliteTransactionContext& c) : context_(c) {}
    /// 读取对象资料，生命周期判断须使用 record。
    Result<std::optional<Blob>> find(BlobId) override;
    /// 沿文件节点读取关联的对象资料。
    Result<std::optional<Blob>> findByNode(NodeId) override;
    /// 按上传身份查找候选对象，供发布结果复核。
    Result<std::optional<BlobId>> candidateForUpload(UploadId) override;
    /// 检查是否仍有节点引用，包括尚未清空的回收站文件。
    Result<bool> hasNodeReference(BlobId) override;
    /// 检查发布中的上传是否仍指向该对象。
    Result<bool> hasUploadReference(BlobId) override;
    /// 按对象标识续页，供维护扫描。
    Result<Page<Blob, BlobId>> list(PageSize, std::optional<BlobId>) override;
    /// 仅新建可用且版本为 1 的对象，不接受预填的无引用时间。
    Result<void> insert(const BlobRecord&) override;

    /// 读取对象状态、版本和无引用时间以决定下一阶段。
    Result<std::optional<BlobRecord>> record(BlobId) override;
    /// 按无引用时间和标识分页定位到期候选。
    Result<Page<BlobRecord, BlobGcPosition>> gcCandidates(UtcTime, PageSize, std::optional<BlobGcPosition>) override;
    /// 按标识重查已经进入删除阶段的对象。
    Result<Page<BlobRecord, BlobId>> deleting(PageSize, std::optional<BlobId>) override;
    /// 汇总待回收对象的数量和占用。
    Result<GcStatistics> gcStatistics() override;
    /// 最后引用移除后按预期版本建立无引用时间。
    Result<BlobRecord> markUnreferenced(BlobId, Revision, UtcTime) override;
    /// 核对版本及引用后保存删除意图，实际文件操作在事务外执行。
    Result<BlobRecord> markDeleting(BlobId, Revision, UtcTime) override;
    /// 仅在删除阶段按预期版本移除对象记录。
    Result<void> eraseDeleting(BlobId, Revision) override;

private:
    SqliteTransactionContext& context_;
};
}  // namespace anof::infrastructure::sqlite
