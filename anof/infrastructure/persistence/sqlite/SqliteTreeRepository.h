// 约定活动树与回收站之间的成员变更和目录复制。

#pragma once
#include <anof/application/ports/DirectoryCopyRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransactionContext.h>
namespace anof::infrastructure::sqlite {
/// 读取活动或回收站子树，按快照条件复制、移动、恢复或永久移除成员。
/// 变更以事务中重读的树为准。调用方须将相关计量和审计纳入同一提交。
class SqliteTreeRepository final : public TreeRepository {
public:
    explicit SqliteTreeRepository(SqliteTransactionContext& c) : context_(c) {}
    /// 按父项优先的映射写入副本，复用文件对象并追加一条目录复制审计。
    Result<NodeDetails> copyDirectory(const DirectoryCopyPlan&, RequestId);
    /// 按预算展开活动节点及后代，返回写入前可复核的快照。
    Result<TreeSnapshot> activeSubtree(NodeId, QueryBudget) override;
    /// 按回收站身份展开同一条目内的成员。
    Result<TreeSnapshot> trashSubtree(TrashId, QueryBudget) override;
    /// 复核来源和目标条件后移动根节点。
    Result<NodeDetails> move(const TreeMutationPlan&) override;
    /// 把活动树整体转入同一回收站条目，断开原父关系。
    Result<void> detach(const TreeSnapshot&, NodeCondition, const TrashEntry&) override;
    /// 在目标路径和条目仍符合条件时恢复成员。
    Result<NodeDetails> restore(const TreeMutationPlan&, TrashCondition) override;
    /// 按预期条目及成员集合永久移除子树，不直接删除物理文件。
    Result<void> eraseMembers(TrashCondition, const TreeSnapshot&) override;

private:
    SqliteTransactionContext& context_;
};
}  // namespace anof::infrastructure::sqlite
