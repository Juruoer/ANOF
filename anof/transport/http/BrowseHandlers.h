// 为列表、历史记录和原路径还原选择调度入口。

#pragma once
#include <anof/application/ports/BrowseDispatcher.h>
#include <anof/transport/http/BrowseProtocol.h>
#include <muduox/net/http/HttpServer.h>
namespace anof::http {
/// 为分页、历史详情、上传历史隐藏和原路径恢复选择处理方式，未匹配时返回空选项。
/// 请求和路径只在选择时借用，调度器和游标签名器须活过完成回调。
std::optional<muduox::net::HttpRequestDecision> browseDecision(const muduox::net::HttpRequest&,
                                                               std::string_view pattern,
                                                               std::optional<std::string_view> routeId, RequestContext,
                                                               BrowseDispatcher&, const CursorAuthenticator&,
                                                               const std::function<bool()>& ready);
}  // namespace anof::http
