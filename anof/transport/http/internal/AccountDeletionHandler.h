#pragma once

#include <anof/application/ports/AccountDeletionDispatcher.h>
#include <muduox/net/http/HttpServer.h>

namespace anof::http::internal {
// 两个注销模板共用；管理员路径的 target 已由路由层解析为自有值。
muduox::net::HttpRequestDecision accountDeletionDecision(const muduox::net::HttpRequest&, RequestContext,
                                                         std::optional<UserId> target, AuthenticationSource, AccountDeletionDispatcher&, const std::function<bool()>& ready);
}  // namespace anof::http::internal
