// 描述目录复制所需的节点映射和事务内写入接口。

#pragma once

#include <anof/application/ports/TreeRepository.h>

namespace anof {
/// 将源节点映射到新节点，保留父子关系时按此表改写父标识。
struct CopyNodeMapping {
    NodeId source;
    NodeId destination;
};

/// 汇总源快照、目标父目录条件和按父节点在前排列的完整映射。
struct DirectoryCopyPlan {
    TreeSnapshot source;
    NodeCondition expected;
    SpaceId destinationSpace;
    NodeCondition destinationParent;
    std::string name;
    UserId creator;
    UtcTime observedAt;
    std::vector<CopyNodeMapping> mapping;  // Parent first, exactly one fresh destination per source.
};

/// 核对复制范围和映射，返回计算目标额度所需的子树汇总。
Result<TreeSummary> validateDirectoryCopyPlan(const DirectoryCopyPlan&);

/// 按复制计划建立整棵目录副本，使用映射中的新标识重建父子关系。
/// 调用者在同一文件事务中扣减额度和节点名额，
/// 复核会话并提交。适配器负责验证完整的有界复制计划，
/// 写入节点与内容关联，仅推进一次父目录版本并记录一次复制审计。
class DirectoryCopyRepository {
public:
    virtual ~DirectoryCopyRepository() = default;

    /// 按计划创建整棵子树并返回新根，调用者还需在当前事务内扣账。
    virtual Result<NodeDetails> copyDirectory(const DirectoryCopyPlan&, RequestId) = 0;
};
}  // namespace anof
