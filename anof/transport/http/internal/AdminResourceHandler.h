// 为注册默认配额和实例传输限制提供管理员路由入口。

#pragma once

#include <anof/application/ports/AdminResourceDispatcher.h>
#include <muduox/net/http/HttpServer.h>

namespace anof::http::internal {
/// 处理管理员对注册默认额度的读写和对实例传输限制的查询。
/// 调用前须匹配对应路由。选择阶段检查请求头，应用负责授权与版本比较。
muduox::net::HttpRequestDecision adminResourceDecision(const muduox::net::HttpRequest&, std::string_view pattern, RequestContext,
                                                       AdminResourceDispatcher&, const std::function<bool()>& ready);
}  // namespace anof::http::internal
