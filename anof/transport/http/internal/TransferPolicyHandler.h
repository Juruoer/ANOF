#pragma once

#include <anof/application/ports/TransferPolicyDispatcher.h>
#include <muduox/net/http/HttpServer.h>

namespace anof::http::internal {
std::optional<muduox::net::HttpRequestDecision> policyDecision(const muduox::net::HttpRequest&, std::string_view pattern,
                                                               std::optional<std::string_view> rawUser, RequestContext, TransferPolicyDispatcher&, TransferCapacityDispatcher&, const std::function<bool()>& ready);
}
