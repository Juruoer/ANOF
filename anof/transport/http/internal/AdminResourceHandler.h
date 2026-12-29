// 为注册默认配额和实例概况及实时占用提供管理员路由入口。

#pragma once
#include <anof/application/ports/AdminResourceDispatcher.h>
#include <anof/application/ports/OverviewDispatcher.h>
#include <muduox/net/http/HttpServer.h>

#include <nlohmann/json_fwd.hpp>

namespace anof::http::internal {
/// 编码概况与独立存储资源共享的字段，不包含 HTTP 标签。
Result<nlohmann::json> storageJson(const StorageView&);
/// 编码账户默认速率的配置、覆盖及实际值。
nlohmann::json defaultRatesJson(const RateDefaultsView&);
/// 处理管理员对注册默认额度的读写和对实例概况及实时占用的查询。
/// 调用前须匹配对应路由。选择阶段检查请求头，应用负责授权与版本比较。
muduox::net::HttpRequestDecision adminResourceDecision(const muduox::net::HttpRequest&, std::string_view pattern,
                                                       RequestContext, AdminResourceDispatcher&, OverviewDispatcher&,
                                                       const std::function<bool()>& ready);
}  // namespace anof::http::internal
