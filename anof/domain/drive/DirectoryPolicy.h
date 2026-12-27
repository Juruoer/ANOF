// 集中声明创建目录时对空间、父路径及计费范围的要求。

#pragma once

#include <anof/domain/drive/Node.h>
#include <anof/domain/drive/Quota.h>
#include <anof/domain/drive/Space.h>
#include <anof/domain/identity/Principal.h>

#include <string_view>

namespace anof {

inline constexpr std::size_t kMaxDirectoryDepth = 128;

/// 检查单个目录名，不把路径当作多级创建请求。
Result<void> validateDirectoryName(std::string_view name);

/// 检查当前身份是否可以在目标空间新增节点。
Result<void> requireCreatePermission(const Principal& principal, const Space& space);

/// 核对父路径与空间、父节点的对应关系，并给新目录预留一级深度。
Result<void> validateDirectoryParent(const Space& space, NodeId parentId, const DirectoryPath& path);

/// 列出创建目录需同时扣账的范围，公共空间还需核对贡献额度。
Result<std::vector<QuotaScope>> directoryQuotaScopes(const Principal& principal, const Space& space);

}  // namespace anof
