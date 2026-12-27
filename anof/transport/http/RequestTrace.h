// 为响应头和交换观测提供同一服务端请求标识。

#pragma once

#include <anof/application/ports/RequestIdentity.h>
#include <muduox/net/http/HttpResponsePolicy.h>

namespace anof::http {

/// 记录一次 HTTP 交换的标识、路由、收发进度和观测时点。
/// 路由只引用静态模板或固定的未匹配标记，记录不含原始目标、头部、正文或凭据摘要。
struct HttpTraceRecord {
    RequestId requestId;
    muduox::net::HttpExchangeId exchange;
    std::optional<muduox::net::HttpRequest::Method> method;
    std::optional<int> status;
    std::optional<muduox::net::HttpResponseSource> source;
    muduox::net::HttpInputState input;
    std::size_t requestBodyBytes;
    std::size_t responseBodyBytes;
    std::chrono::steady_clock::time_point started;
    std::optional<std::chrono::steady_clock::time_point> committed;
    std::optional<std::chrono::steady_clock::time_point> ended;
    std::optional<muduox::net::HttpExchangeOutcome> outcome;
    std::optional<muduox::net::HttpCancelReason> reason;
    std::string_view route = "unmatched";  // 仅引用静态模板，不借用请求
};

/// 分开接收响应提交和交换终止通知，提交状态不能证明客户端已收完。
struct HttpObservation {
    // 所属 loop 同步调用；sink 必须非阻塞且有界。终态记录只来自 finished。
    std::function<void(HttpTraceRecord)> committed;
    std::function<void(HttpTraceRecord)> finished;
};

/// 为同一交换的响应头、提交记录和结束记录提供一致的请求标识。
/// 生成的策略和观测工厂复制回调并借用标识生成器，生成器须活过所有使用这些策略的交换。
class RequestTrace {
public:
    RequestTrace(const RequestIdentity& identity, HttpObservation observation = {});
    /// 由连接和请求序号取得可重复计算的关联 ID。
    RequestId requestId(muduox::net::HttpExchangeId exchange) const;
    /// 创建响应头策略，设置服务端请求标识和禁止存储的缓存策略，保留下载响应的私有缓存限制。
    muduox::net::HttpResponseHeaderPolicy headerPolicy() const;
    /// 创建交换观测器工厂，把调用方提供的提交和结束回调绑定到同一请求标识。
    muduox::net::HttpExchangeObserverFactory observerFactory() const;

private:
    const RequestIdentity* identity_;
    HttpObservation observation_;
};

}  // namespace anof::http
