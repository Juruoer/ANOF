#include <anof/application/ports/DirectoryCopyRepository.h>
#include <anof/domain/drive/DirectoryPolicy.h>

#include <map>
#include <set>

namespace anof {
Result<TreeSummary> validateDirectoryCopyPlan(const DirectoryCopyPlan& plan) {
    auto summary = summarizeTree(plan.source);
    if (!summary) return summary.error();
    auto name = validateDirectoryName(plan.name);
    if (!name) return name.error();
    if (plan.mapping.size() != plan.source.members.size() || plan.mapping.front().source != plan.source.root)
        return ErrorCode::IntegrityError;

    std::map<NodeId, const NodeDetails*> members;
    for (const auto& member : plan.source.members) members.emplace(member.node.metadata.id, &member.node);
    const auto& root = *members.at(plan.source.root);
    if (root.metadata.id != plan.expected.id || root.metadata.revision != plan.expected.revision)
        return ErrorCode::PreconditionFailed;
    if (!root.metadata.parentId) return ErrorCode::Forbidden;
    if (!std::holds_alternative<DirectoryContent>(root.content)) return ErrorCode::InvalidArgument;
    if (members.count(plan.destinationParent.id)) return ErrorCode::DirectoryCycle;

    // 按映射顺序验证父节点是否已出现，同时要求每个源节点只复制一次且目标标识互不冲突。
    std::set<NodeId> visited;
    std::set<NodeId> generated;
    for (const auto& entry : plan.mapping) {
        const auto found = members.find(entry.source);
        if (found == members.end() || members.count(entry.destination) || entry.destination == plan.destinationParent.id ||
            !generated.insert(entry.destination).second) return ErrorCode::IntegrityError;
        if (entry.source != plan.source.root && !visited.count(*found->second->metadata.parentId))
            return ErrorCode::IntegrityError;
        if (!visited.insert(entry.source).second) return ErrorCode::IntegrityError;
    }
    return summary;
}
}  // namespace anof
