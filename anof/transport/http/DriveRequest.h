// 解析节点、回收站条件与移动、复制操作的目标。

#pragma once
#include <anof/application/drive/DriveCommands.h>
#include <anof/transport/http/IdentityRequest.h>
namespace anof::http {
/// 按标签本身解析节点或回收站条件，不提前判断资源是否匹配。
Parsed<DriveCondition> parseDriveTag(std::string_view);
/// 从唯一 If-Match 读取条件，缺失与非法分别报告。
Parsed<DriveCondition> parseDriveCondition(const muduox::net::HttpHeaders&);
/// 构造节点移动或改名命令。至少提供新父目录或新名称，未提供的分量保留为空。
Parsed<UpdateNodeCommand> parseUpdateNode(std::string_view, NodeId, DriveCondition);
/// 构造节点复制命令。目标空间、父节点和名称须同时给出，源条件单独传递。
Parsed<CopyNodeCommand> parseCopyNode(std::string_view, NodeId, DriveCondition);
}  // namespace anof::http
