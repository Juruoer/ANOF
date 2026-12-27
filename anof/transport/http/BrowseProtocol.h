// 定义分页查询、游标认证及历史操作的请求转换。

#pragma once
#include <anof/application/browse/BrowseCommands.h>
#include <anof/application/ports/CursorAuthenticator.h>
#include <anof/transport/http/IdentityRequest.h>

namespace anof::http {
/// 为已验证的位置签名，字段和 ID 类型必须属于同一列表。
template <class Field, class Id>
Result<std::string> encodeListingCursor(const BoundListingCursor<Field, Id>&, const CursorAuthenticator&);
/// 验证签名后恢复排序与查询绑定，当前用户及实例由应用复核。
template <class Field, class Id>
Result<BoundListingCursor<Field, Id>> decodeListingCursor(std::string_view, const CursorAuthenticator&);
/// 解析目录子项查询，续页时核对路径与游标中的父节点。
Result<BrowseChildrenCommand> parseBrowseChildren(std::string_view parent, std::string_view query, const CursorAuthenticator&);
/// 构造节点搜索命令，将空间和搜索文本绑定到分页条件，拒绝换条件续页。
Result<BrowseSearchCommand> parseBrowseSearch(std::string_view query, const CursorAuthenticator&);
/// 校验回收站空间及可选根节点筛选。
Result<BrowseTrashCommand> parseBrowseTrash(std::string_view query, const CursorAuthenticator&);
/// 将用户列表查询转为浏览命令，拒绝未支持的排序和分页参数。
Result<BrowseUsersCommand> parseBrowseUsers(std::string_view query, const CursorAuthenticator&);
/// 解析邀请列表查询，续页时保留游标中的基准时间。
Result<BrowseInvitesCommand> parseBrowseInvites(std::string_view query, const CursorAuthenticator&);
/// 上传历史的分页浏览与创建键核对使用不同的命令。
using UploadHistoryQuery = std::variant<BrowseUploadsCommand, FindUploadHistoryCommand>;
/// 将上传查询转换为历史分页或按创建键查找的命令。按键查找时禁止游标和排序参数。
Result<UploadHistoryQuery> parseBrowseUploads(std::string_view query, const CursorAuthenticator&);
/// 构造上传历史隐藏命令，只接受显式隐藏，不删除上传任务。
Parsed<HideUploadHistoryCommand> parseHideUploadHistory(std::string_view body, UploadId);
/// 构造回收站原路径恢复命令。正文须为空对象，条件种类交由应用授权后比较。
Parsed<RestoreOriginalPathCommand> parseRestoreOriginalPath(std::string_view body, TrashId, DriveCondition);
}  // namespace anof::http
