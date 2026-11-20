#pragma once
#include <anof/application/drive/DriveCommands.h>
#include <anof/application/identity/IdentityCommands.h>
#include <anof/application/transfer/TransferCommands.h>

#include <nlohmann/json.hpp>
namespace anof::http::internal {
Result<nlohmann::json> uploadJson(const UploadView&);
Result<nlohmann::json> trashJson(const TrashView&);
Result<nlohmann::json> inviteJson(const InviteInfo&);
}  // namespace anof::http::internal
