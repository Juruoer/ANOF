// 提供批量命令的路由选择和注销列表专用游标。
// 注销列表的查询与游标编解码在 BrowseProtocol.cc 中实现，批次调度和回执转换见 BatchHandler.cc。

#pragma once
#include <anof/application/ports/BatchDispatcher.h>
#include <anof/application/ports/CursorAuthenticator.h>
#include <anof/application/ports/HistoryDeletionDispatcher.h>
#include <anof/application/ports/ShareDispatcher.h>
#include <muduox/net/http/HttpServer.h>

namespace anof::http::internal {
/// 检查注销任务筛选条件与认证游标的绑定。
Result<ListDeletions> parseDeletionList(std::string_view query, const CursorAuthenticator&);
/// 为应用返回的注销任务位置生成有界签名游标。
Result<std::string> encodeDeletionCursor(const DeletionListCursor&, const CursorAuthenticator&);
/// 收齐保存请求，校验规范目标和来源集合。账户与短期分享凭据已由访客入口分别提取。
muduox::net::HttpRequestDecision saveDecision(ShareActionDispatcher&, RequestContext, ShareAccess, const std::function<bool()>& ready);
/// 为批量写入及注销列表建立异步交换，未匹配时交还外层选择器。
std::optional<muduox::net::HttpRequestDecision> batchDecision(const muduox::net::HttpRequest&, std::string_view pattern,
                                                              RequestContext, AuthenticationSource,
                                                              ManagementBatchDispatcher&, DriveBatchDispatcher&,
                                                              HistoryDeletionDispatcher&, ShareDispatcher&,
                                                              const CursorAuthenticator&,
                                                              const std::function<bool()>& ready);
}  // namespace anof::http::internal
