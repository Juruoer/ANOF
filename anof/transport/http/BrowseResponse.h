#pragma once
#include <anof/transport/http/BrowseProtocol.h>
namespace anof::http {
Result<JsonResponse> browseNodesResponse(const BrowseNodePage&, RequestId, const CursorAuthenticator&);
Result<JsonResponse> browseUsersResponse(const BrowseUserPage&, RequestId, const CursorAuthenticator&);
Result<JsonResponse> browseInvitesResponse(const InviteListingPage&, RequestId, const CursorAuthenticator&);
Result<JsonResponse> browseTrashResponse(const BrowseTrashPage&, RequestId, const CursorAuthenticator&);
Result<JsonResponse> browseUploadsResponse(const BrowseUploadPage&, RequestId, const CursorAuthenticator&);
Result<JsonResponse> historicalTrashResponse(const HistoricalTrashView&, RequestId);
Result<JsonResponse> uploadHistoryResponse(const UploadHistoryView&, RequestId);
Result<JsonResponse> uploadHistoryLookupResponse(const UploadHistoryView&, RequestId);
Result<JsonResponse> hiddenHistoryResponse(const UploadHistoryVisibility&, RequestId);
}  // namespace anof::http
