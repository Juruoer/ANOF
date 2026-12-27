// 为历史查询与写入回执共用相同的字段白名单。
// 上传、回收站和邀请的编码分别由 TransferResponse.cc、DriveResponse.cc 和 IdentityResponse.cc 实现。

#pragma once
#include <anof/application/drive/DriveCommands.h>
#include <anof/application/identity/IdentityCommands.h>
#include <anof/application/transfer/TransferCommands.h>

#include <nlohmann/json.hpp>
namespace anof::http::internal {
/// 编码上传状态及原始和当前目标，不发起额外查询。
Result<nlohmann::json> uploadJson(const UploadView&);
/// 编码删除时保存的路径和回收站元数据。
Result<nlohmann::json> trashJson(const TrashView&);
/// 编码邀请列表的公开元信息，不包含邀请码。
Result<nlohmann::json> inviteJson(const InviteInfo&);
}  // namespace anof::http::internal
