// 连接分享管理、访客授权与下载，分页沿用 BrowseProtocol.cc 的认证编码。
#pragma once
#include <anof/application/ports/CursorAuthenticator.h>
#include <anof/application/ports/SessionTokenCodec.h>
#include <anof/application/ports/ShareDispatcher.h>
#include <anof/transport/http/BrowserSecurity.h>
#include <muduox/net/http/HttpServer.h>
namespace anof::http::internal {
/// 解析本人分享分页或创建键查询，仅从已认证的续页位置恢复所有者。
Result<ListShares> shareQuery(std::string_view, const CursorAuthenticator&);
/// 将位置绑定到当前分享与父目录，访问资格由应用重新验证。
Result<ListSharedChildren> childQuery(std::string_view, ShareAccess, NodeId, const CursorAuthenticator&);
/// 按最后一条记录签发管理列表的续页游标。
Result<std::string> shareCursor(UserId, PageSize, const SharePosition&, const CursorAuthenticator&);
/// 按名称和节点标识签发访客目录的续页游标。
Result<std::string> childCursor(ShareId, NodeId, PageSize, const ChildPosition&, const CursorAuthenticator&);
/// 选择已提取账户凭据的分享管理请求，批量操作由 BatchHandler 处理。
muduox::net::HttpRequestDecision ownerDecision(const muduox::net::HttpRequest&, std::string_view,
                                               std::optional<std::string_view>, RequestContext, ShareDispatcher&,
                                               const CursorAuthenticator&, const std::function<bool()>&);
/// 校验独立的分享与账户凭据，选择兑换、保存、访客读取或预览下载回调。端口须活过所有异步操作。
muduox::net::HttpRequestDecision visitorDecision(const muduox::net::HttpRequest&, std::string_view,
                                                 std::optional<std::string_view>, std::optional<std::string_view>,
                                                 RequestId, const BrowserRequest&, const BrowserSecurity&,
                                                 const SessionTokenCodec&, ShareDispatcher&, ShareActionDispatcher&, const CursorAuthenticator&,
                                                 const std::function<bool()>&);
}  // namespace anof::http::internal
