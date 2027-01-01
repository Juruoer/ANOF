// 处理个人安全记录、管理员审计及按需存储统计。
#pragma once

#include <anof/application/ports/ActivityDispatcher.h>
#include <anof/application/ports/CursorAuthenticator.h>
#include <anof/transport/http/JsonResponse.h>
#include <muduox/net/http/HttpServer.h>

#include <functional>
#include <optional>
#include <string_view>

namespace anof::http::internal {
/// 检查已匹配路由的输入，在收体结束后提交一次查询。调度器及签名器须覆盖所有在途请求。
muduox::net::HttpRequestDecision activityDecision(const muduox::net::HttpRequest&, std::string_view pattern,
                                                  std::optional<std::string_view> user, RequestContext,
                                                  ActivityDispatcher&, const CursorAuthenticator&, const std::function<bool()>& ready);
/// 按视角解析查询及已认证的位置。只有管理审计可设置 related，身份和实例留给应用核对。
Result<ActivityFilter> activityFilter(std::string_view query, ActivityScope, std::optional<UserId>& related,
                                      const CursorAuthenticator&);
/// 返回对外固定名称，非法枚举返回空视图。
std::string_view activityName(ActivityType);
/// 返回事件分类的协议名称，非法枚举返回空视图。
std::string_view activityName(ActivityCategory);
/// 对应用已绑定的末项位置签名，拒绝无效位置。
Result<std::string> activityToken(const ActivityCursor&, const CursorAuthenticator&);
/// 仅编码个人可见字段，核对页序与续页绑定。
Result<JsonResponse> securityResponse(const SecurityEventPage&, const SecurityEventsCommand&, RequestId, const CursorAuthenticator&);
/// 编码管理事实及关联账户，核对筛选与末项位置。
Result<JsonResponse> auditResponse(const AdminAuditPage&, const AuditEventsCommand&, RequestId, const CursorAuthenticator&);
/// 核对完整账本并输出同一快照的逻辑量、引用节省量和物理量。
Result<JsonResponse> statisticsResponse(const StorageComposition&, RequestId);
}  // namespace anof::http::internal
