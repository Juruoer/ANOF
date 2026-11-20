#pragma once
#include <anof/application/browse/BrowseCommands.h>
#include <anof/application/ports/CursorAuthenticator.h>
#include <anof/transport/http/IdentityRequest.h>

namespace anof::http {
template <class Field, class Id>
Result<std::string> encodeListingCursor(const BoundListingCursor<Field, Id>&, const CursorAuthenticator&);
template <class Field, class Id>
Result<BoundListingCursor<Field, Id>> decodeListingCursor(std::string_view, const CursorAuthenticator&);
Result<BrowseChildrenCommand> parseBrowseChildren(std::string_view parent, std::string_view query, const CursorAuthenticator&);
Result<BrowseSearchCommand> parseBrowseSearch(std::string_view query, const CursorAuthenticator&);
Result<BrowseTrashCommand> parseBrowseTrash(std::string_view query, const CursorAuthenticator&);
Result<BrowseUsersCommand> parseBrowseUsers(std::string_view query, const CursorAuthenticator&);
Result<BrowseInvitesCommand> parseBrowseInvites(std::string_view query, const CursorAuthenticator&);
using UploadHistoryQuery = std::variant<BrowseUploadsCommand, FindUploadHistoryCommand>;
Result<UploadHistoryQuery> parseBrowseUploads(std::string_view query, const CursorAuthenticator&);
Parsed<HideUploadHistoryCommand> parseHideUploadHistory(std::string_view body, UploadId);
Parsed<RestoreOriginalPathCommand> parseRestoreOriginalPath(std::string_view body, TrashId, DriveCondition);
}  // namespace anof::http
