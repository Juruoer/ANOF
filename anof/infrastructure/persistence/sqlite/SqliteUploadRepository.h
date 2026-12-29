// 提供按创建键、账户与巡检位置访问上传记录的仓储。

#pragma once
#include <anof/application/ports/DriveMetadataStore.h>
#include <anof/application/ports/HistoryDeletion.h>
#include <anof/application/ports/UploadCapacityRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransactionContext.h>
namespace anof::infrastructure::sqlite {
/// 登记上传并按条件推进上传状态。查询和写入借用调用方的事务。
/// 重复创建按账户和客户端键识别。推进时须匹配原状态、代次与确认偏移，文件同步和清理由调用方查证。
class SqliteUploadRepository final : public DriveUploadRepository, public UploadCapacityRepository, public UploadDeletionRepository {
public:
    /// 查询仍占用登记键的删除证据，过期但未清理的证据仍然有效。
    Result<std::optional<UploadDeletion>> deletionByKey(UserId, OperationId) override;
    /// 按原所有者和上传身份检查删除事实，不暴露历史内容。
    Result<std::optional<UploadDeletion>> deletionById(UserId, UploadId) override;
    /// 同事务释放业务名额并审计，仍待清理时保留原上传和物理责任。
    Result<void> deleteHistory(UserId, UploadId, RequestId, UtcTime) override;
    /// 分批清除到期证据。残行随清理确认移除，存在残行时保留原键。
    Result<std::size_t> pruneDeleted(UtcTime, PageSize) override;
    /// 注销阶段在全部上传责任解除后按账户分批遗忘原键。
    Result<std::size_t> forgetDeletedByUser(UserId, PageSize) override;
    explicit SqliteUploadRepository(SqliteTransactionContext& c) : context_(c) {}
    /// 按 ID 取回原始上传，供清理和恢复核对代次。对外查询须先在同一快照排除删除证据。
    Result<std::optional<Upload>> find(UploadId) override;
    /// 按账户与客户端创建键查询，不能跨账户复用。
    Result<std::optional<Upload>> findByClientId(UserId, OperationId) override;
    /// 取得账户和实例的活动数及记录总量。
    Result<UploadCounts> counts(UserId) override;
    /// 按账户遍历上传记录，删除证据在分页前排除，清理责任另由 scan 查询。
    Result<Page<Upload, UploadPosition>> list(UserId, PageSize, std::optional<UploadPosition>) override;
    /// 按巡检目的和截止时间分批选择上传。
    Result<Page<Upload, UploadPosition>> scan(UploadScan, UtcTime, PageSize, std::optional<UploadPosition>) override;
    /// 计算仍承诺写入的字节数，内容格式的物理开销另行核算。
    Result<ByteCount> unwrittenCommitment() override;
    /// 只统计目标账户的登记使用情况。
    Result<UserUploadCounts> userCounts(UserId) override;
    /// 在指定容量限制下登记上传。先判重复创建键，再按账户与实例限制依次检查活动数及总数。
    Result<void> insertWithLimits(const Upload&, const UploadCapacityLimits&) override;
    /// 仅遗忘到期且无清理责任的终态记录，可限定账户。
    Result<std::size_t> pruneExpiredHistory(UtcTime, PageSize, std::optional<UserId>) override;
    /// 批量标记未取消的活动上传，不返回逐项清单。
    Result<void> markUserCancellation(UserId) override;
    /// 按领域默认容量限制登记初始上传。
    Result<void> insert(const Upload&) override;
    /// 用新上传记录替换匹配的旧记录。核对状态、代次和已确认偏移，拒绝过时结果。
    Result<void> replace(UploadId, UploadMatch, const Upload&) override;
    /// 标记取消并返回受影响的上传身份，供后续调度。
    Result<std::vector<UploadId>> requestUserCancellation(UserId) override;
    /// 按代次和时点删除符合遗忘条件的终态记录。
    Result<void> eraseTerminal(UploadId, UploadGeneration, UtcTime) override;

    /// 写入已发布节点被永久移除的事实，保留上传结果历史。
    Result<NodeCount> markResultsDeleted(const std::vector<NodeId>&, UtcTime) override;

private:
    SqliteTransactionContext& context_;
};
}  // namespace anof::infrastructure::sqlite
