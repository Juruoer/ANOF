// 在所属快照和事务内查询分享，禁止读快照向下转换为写端口。
#pragma once
#include <anof/application/ports/ShareRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransactionContext.h>
namespace anof::infrastructure::sqlite {
/// 读写视图复用查询，借用的上下文仅在外围事务开始后、结束前使用。
template <class Port>
class ShareQueries : public Port {
protected:
    SqliteTransactionContext& ctx_;
    PasswordHashLimits limits_;

public:
    ShareQueries(SqliteTransactionContext& context, PasswordHashLimits limits) : ctx_(context), limits_(limits) {}

    /// 核对在线保护对象与启动时确认的实例绑定。
    Result<ShareKeyId> shareKeyId() override;
    /// 读取含失效历史的记录，不返回秘密。
    Result<std::optional<ShareInfo>> findShare(ShareId) override;
    /// 在本人保留的记录内精确查找创建键。
    Result<std::optional<ShareInfo>> findShareByKey(UserId, OperationId) override;
    /// 取出自有的凭据快照，事务外验密后须再次核对授权。
    Result<std::optional<ShareCredentials>> credentials(ShareId) override;
    /// 分页读取本人记录。失效原因和期限由当前时间及持久状态共同判定。
    Result<Page<ShareInfo, SharePosition>> listShares(UserId, PageSize, std::optional<SharePosition>) override;
    /// 以创建准入使用的条件统计本人及实例活动名额。
    Result<ShareCounts> shareCounts(UserId, UtcTime) override;
    /// 同一快照核对有效性、所有者、私有空间及活动祖先链。无权与越界均返回 NotFound。
    Result<SharedNode> resolve(ShareId, NodeId, UtcTime) override;
    /// 在 resolve 的相同限制下按名称字节和 ID 分页，不返回根以上的信息。
    Result<Page<SharedNode, ChildPosition>> children(ShareId, NodeId, UtcTime, PageSize, std::optional<ChildPosition>) override;
};
/// 写入及审计只参与当前元数据事务，不自行提交。
class SqliteShares : public ShareQueries<ShareRepository> {
public:
    using ShareQueries::ShareQueries;

    /// 原子登记独立链接及凭据。创建键冲突优先于活动限额。
    Result<void> createShare(const ShareInfo&, const ShareCredentials&, const SharingSettings&, RequestId) override;
    /// 在已复核的回看事务中追加审计，禁止保存原码。
    Result<void> recordReveal(UserId, ShareId, RequestId, UtcTime) override;
    /// 返回是否首次撤销。重复操作不能重置失效时间。
    Result<bool> revokeShare(UserId, ShareId, RequestId, UtcTime) override;
    /// 删除历史与凭据，仍有效的链接同时终止授权。
    Result<void> deleteShare(UserId, ShareId, RequestId, UtcTime) override;
    /// 回收根或祖先前，在树关系仍完整的同一事务内撤销整个子树上的链接。
    Result<void> revokeSubtree(NodeId, UtcTime) override;
    /// 受理注销时终止该用户全部授权，不依赖清理任务何时结束。
    Result<void> revokeOwner(UserId, UtcTime) override;
    /// 仅更新仍存在的记录，迟到通知不插入新行。
    Result<void> observe(ShareId, ShareObservation) override;
    /// 每轮合计最多处理 limit 条自然到期和历史删除。
    Result<std::size_t> maintainShares(UtcTime, ShareDays retention, PageSize limit) override;
};
}  // namespace anof::infrastructure::sqlite
