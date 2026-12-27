// 区分私有与公共空间，记录根目录及空间所属身份。

#pragma once

#include <anof/core/Id.h>

#include <optional>

namespace anof {

/// 区分公共与私有空间，决定授权和计费方式。
enum class SpaceKind { Private,
                       Public };

/// 提供空间归属与目录入口，供节点操作核对边界。
struct Space {
    SpaceId id;
    SpaceKind kind;
    std::optional<UserId> ownerId;
    NodeId rootNodeId;
};

}  // namespace anof
