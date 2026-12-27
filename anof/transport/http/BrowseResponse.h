// 为分页、历史详情及可见性变更提供响应入口。

#pragma once
#include <anof/transport/http/BrowseProtocol.h>
namespace anof::http {
/// 目录和搜索共用节点页，下一页保留原查询范围。
Result<JsonResponse> browseNodesResponse(const BrowseNodePage&, RequestId, const CursorAuthenticator&);
/// 生成用户列表，不输出认证材料。
Result<JsonResponse> browseUsersResponse(const BrowseUserPage&, RequestId, const CursorAuthenticator&);
/// 编码邀请列表和续页游标，拒绝游标与页面的基准时间不一致的结果。
Result<JsonResponse> browseInvitesResponse(const InviteListingPage&, RequestId, const CursorAuthenticator&);
/// 编码回收站页并保留每项删除时的路径。
Result<JsonResponse> browseTrashResponse(const BrowseTrashPage&, RequestId, const CursorAuthenticator&);
/// 将上传历史页转换为与变更回执一致的展示字段。
Result<JsonResponse> browseUploadsResponse(const BrowseUploadPage&, RequestId, const CursorAuthenticator&);
/// 返回历史条目及回收站条件标签。
Result<JsonResponse> historicalTrashResponse(const HistoricalTrashView&, RequestId);
/// 返回单个上传的历史详情。
Result<JsonResponse> uploadHistoryResponse(const UploadHistoryView&, RequestId);
/// 将创建键命中的任务包装为无后页的单项列表。
Result<JsonResponse> uploadHistoryLookupResponse(const UploadHistoryView&, RequestId);
/// 仅在结果带有隐藏时间时生成隐藏回执。
Result<JsonResponse> hiddenHistoryResponse(const UploadHistoryVisibility&, RequestId);
}  // namespace anof::http
