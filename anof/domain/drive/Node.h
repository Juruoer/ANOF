// 描述空间内节点的身份、名称和父子关系。

#pragma once

#include <anof/core/Clock.h>
#include <anof/core/Id.h>
#include <anof/core/Quantity.h>

#include <optional>
#include <string>
#include <vector>

namespace anof {

/// 提供路径校验所需的目录状态，调用时仍需核对所在空间。
struct DirectorySnapshot {
    NodeId id;
    SpaceId spaceId;
    std::optional<NodeId> parentId;
    std::string name;
    UserId createdBy;
    Revision revision;
    UtcTime createdAt;
    UtcTime updatedAt;
};

/// 描述尚待插入的目录，父节点决定挂载位置。
struct NewDirectory {
    NodeId id;
    SpaceId spaceId;
    NodeId parentId;
    std::string name;
    UserId createdBy;
    UtcTime createdAt;
};

/// 从空间根到目标父目录。适配层保证全部活动、全部目录且无隐藏的回收站祖先。
using DirectoryPath = std::vector<DirectorySnapshot>;

/// 记录创建目录的审计事实，与新节点一起提交。
struct DirectoryCreatedEvent {
    UserId actor;
    SpaceId spaceId;
    NodeId nodeId;
    NodeId parentId;
    RequestId requestId;
    UtcTime occurredAt;
};

}  // namespace anof
