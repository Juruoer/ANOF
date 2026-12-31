// 在事务内读取有界子树，执行移动、移入回收站、恢复和清除。

#pragma once
#include <anof/domain/drive/TreePolicy.h>
namespace anof {
/// 描述一次树变更所依据的节点集合和写入条件。
struct TreeMutationPlan {
    TreeSnapshot expected;
    NodeCondition rootCondition;
    NodeId destination;
    std::string name;
    UtcTime occurredAt;
};

/// 在同一快照中读取有限大小的子树供权限和计量检查。
class TreeReader {
public:
    virtual ~TreeReader() = default;

    /// 返回完整活动树或最多1001个节点的超限证据；不得静默截断成可写树。
    /// 指定 activeTreeLimit 时最多读取该上限加一项，超出返回 TreeLimitExceeded。
    /// 查询本身的候选、时间或指令预算耗尽仍返回 QueryLimitExceeded。
    virtual Result<TreeSnapshot> activeSubtree(NodeId, QueryBudget) = 0;

    /// 读取回收记录对应的子树，供恢复或永久清除前检查。
    virtual Result<TreeSnapshot> trashSubtree(TrashId, QueryBudget) = 0;
};

/// 修改子树连接关系，调用方须同时维护回收记录与额度。
class TreeRepository : public TreeReader {
public:
    /// 条件计划须在当前事务读取；复核成员ID/revision、名称、空间、祖先和完整行数。
    /// 这些操作负责各受影响Node/直接父revision，外层不得重复推进。
    virtual Result<NodeDetails> move(const TreeMutationPlan&) = 0;

    /// 将子树从活动目录树摘下，保留恢复所需的内部关联。
    /// 同一事务内终止子树中每个节点的分享，恢复原树也不得重新授权。
    virtual Result<void> detach(const TreeSnapshot&, NodeCondition, const TrashEntry&) = 0;

    /// 将回收子树重新挂接到目标位置。
    virtual Result<NodeDetails> restore(const TreeMutationPlan&, TrashCondition) = 0;

    /// 只删除匹配条目的完整成员；外层同事务处理额度、Upload证据、Blob引用及条目行。
    virtual Result<void> eraseMembers(TrashCondition, const TreeSnapshot&) = 0;
};
}  // namespace anof
