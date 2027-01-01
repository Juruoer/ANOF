// 启动对账期间保存已校验的回收成员归属，避免每条上传历史重新展开所有回收树。
#pragma once
#include <anof/core/Id.h>
#include <anof/domain/drive/NodeAccounting.h>

#include <map>
#include <optional>
namespace anof::recovery {
/// 回收目录只在展开时保留完整树，完成记录只需要这些归属证据。
struct Recycled {
    SpaceId space;
    UserId creator;
    std::optional<BlobId> blob;
};

/// 以实例节点上限约束内存。即使两条记录内容相同，重复归属也属于损坏。
class RecycledIndex {
public:
    /// 一次登记一名成员，不保留名称、路径或内容。
    Result<void> insert(NodeId id, Recycled member) {
        if (rows_.size() >= kInstanceNodeLimit || !rows_.emplace(id, member).second) return ErrorCode::IntegrityError;
        return {};
    }
    /// 查找完成记录的目标，返回值只在本次启动快照内借用。
    const Recycled* find(NodeId id) const {
        auto it = rows_.find(id);
        return it == rows_.end() ? nullptr : &it->second;
    }

private:
    std::map<NodeId, Recycled> rows_;
};
}  // namespace anof::recovery
