#pragma once

#include <anof/application/ports/AdminResourceDispatcher.h>
#include <muduox/net/http/HttpServer.h>

namespace anof::http::internal {
muduox::net::HttpRequestDecision adminResourceDecision(const muduox::net::HttpRequest&, std::string_view pattern, RequestContext,
                                                        AdminResourceDispatcher&, const std::function<bool()>& ready);
}  // namespace anof::http::internal
