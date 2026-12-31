// 为一次分享保存的预检或逐项提交分配整批节点预算。
#pragma once

#include <anof/application/ports/TreeRepository.h>

namespace anof {
/// 预检与执行分别从满额开始。读取只限制本次展开量，失败项不会扣掉后续项的名额。
class ShareSaveBudget {
public:
    std::size_t remaining() const noexcept { return remaining_; }

    /// 在调用者已授权的快照或事务内读取完整子树，预算耗尽后不再查询。
    Result<TreeSnapshot> read(TreeReader& trees, NodeId root) const {
        if (!remaining_) return ErrorCode::TreeLimitExceeded;
        QueryBudget budget;
        budget.activeTreeLimit = remaining_;
        auto tree = trees.activeSubtree(root, budget);
        if (!tree) return tree.error();
        if (tree.value().root != root || tree.value().members.empty()) return ErrorCode::IntegrityError;
        if (tree.value().members.size() > remaining_) return ErrorCode::TreeLimitExceeded;
        return tree;
    }

    /// 预检累计互不重叠的节点。执行阶段只在明确提交后扣除，提交未知时停止整批。
    Result<void> charge(std::size_t count) {
        if (!count) return ErrorCode::InvalidArgument;
        if (count > remaining_) return ErrorCode::TreeLimitExceeded;
        remaining_ -= count;
        return {};
    }

private:
    std::size_t remaining_ = kTreeOperationLimit;
};
}  // namespace anof
