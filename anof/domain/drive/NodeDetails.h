// 为节点附加文件或目录特有的信息，提供子项分页和根目录的读取结果。

#pragma once

#include <anof/core/Page.h>
#include <anof/domain/drive/Node.h>

#include <array>
#include <variant>

namespace anof {
/// 文件的原文长度与摘要，不包含底层存储位置。
struct FileContentMetadata {
    ByteCount size;
    std::array<std::uint8_t, 32> sha256;
};

/// 目录分支的标记，目录没有可下载的文件内容。
struct DirectoryContent {};

/// 将节点的通用信息与对应类型的内容信息一起返回。文件携带原文长度和摘要，目录只携带类型标记。
struct NodeDetails {
    DirectorySnapshot metadata;
    std::variant<DirectoryContent, FileContentMetadata> content;
};

/// 按子节点顺序继续查询时需要的定位值。
struct ChildPosition {
    std::string name;
    NodeId id;
};

/// 描述空间的入口目录，供调用方从根开始遍历。
struct RootDirectory {
    NodeId id;
    SpaceId spaceId;
    UserId createdBy;
    UtcTime createdAt;
};
}  // namespace anof
