#pragma once
#include <anof/application/ports/InviteHistoryDispatcher.h>
#include <anof/application/ports/BatchDispatcher.h>
#include <anof/application/ports/CursorAuthenticator.h>
#include <muduox/net/http/HttpServer.h>

namespace anof::http::internal {
Result<ListDeletions> parseDeletionList(std::string_view query, const CursorAuthenticator&);
Result<std::string> encodeDeletionCursor(const DeletionListCursor&, const CursorAuthenticator&);
std::optional<muduox::net::HttpRequestDecision> batchDecision(const muduox::net::HttpRequest&, std::string_view pattern,
                                                              RequestContext, AuthenticationSource, ManagementBatchDispatcher&, DriveBatchDispatcher&, InviteHistoryDispatcher&, const CursorAuthenticator&, const std::function<bool()>& ready);
}  // namespace anof::http::internal
