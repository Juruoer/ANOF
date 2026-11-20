#pragma once
#include <anof/application/drive/DriveCommands.h>
#include <anof/transport/http/IdentityResponse.h>
namespace anof::http {
Result<JsonResponse> copiedNodeResponse(const NodeDetails&, RequestId);
Result<JsonResponse> restoredNodeResponse(const NodeDetails&, RequestId);
Result<JsonResponse> trashResponse(const TrashView&, RequestId);
Result<JsonResponse> trashedNodeResponse(const TrashView&, RequestId);
}  // namespace anof::http
