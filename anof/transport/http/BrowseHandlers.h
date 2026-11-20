#pragma once
#include <anof/application/ports/BrowseDispatcher.h>
#include <anof/transport/http/BrowseProtocol.h>
#include <muduox/net/http/HttpServer.h>
namespace anof::http {
std::optional<muduox::net::HttpRequestDecision> browseDecision(const muduox::net::HttpRequest&, std::string_view pattern,
                                                               std::optional<std::string_view> routeId, RequestContext, BrowseDispatcher&, const CursorAuthenticator&, const std::function<bool()>& ready);
}
