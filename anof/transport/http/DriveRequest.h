#pragma once
#include <anof/application/drive/DriveCommands.h>
#include <anof/transport/http/IdentityRequest.h>
namespace anof::http {
Parsed<DriveCondition> parseDriveTag(std::string_view);
Parsed<DriveCondition> parseDriveCondition(const muduox::net::HttpHeaders&);
Parsed<UpdateNodeCommand> parseUpdateNode(std::string_view, NodeId, DriveCondition);
Parsed<CopyNodeCommand> parseCopyNode(std::string_view, NodeId, DriveCondition);
}  // namespace anof::http
