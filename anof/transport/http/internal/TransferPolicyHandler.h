// 为并发、速率和本人登记容量提供统一路由选择。

#pragma once

#include <anof/application/ports/TransferPolicyDispatcher.h>
#include <muduox/net/http/HttpServer.h>

namespace anof::http::internal {
/// 为传输并发、速率和本人上传容量请求选择异步处理方式，未匹配时返回空选项。
/// 仅管理员指定账户时提供 rawUser，选择时将目标解析为自有值。
std::optional<muduox::net::HttpRequestDecision> policyDecision(const muduox::net::HttpRequest&,
                                                               std::string_view pattern,
                                                               std::optional<std::string_view> rawUser, RequestContext,
                                                               TransferPolicyDispatcher&, TransferCapacityDispatcher&,
                                                               const std::function<bool()>& ready);
}  // namespace anof::http::internal
