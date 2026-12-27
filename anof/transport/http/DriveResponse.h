// 提供节点复制、还原及移入回收站的响应。

#pragma once
#include <anof/application/drive/DriveCommands.h>
#include <anof/transport/http/IdentityResponse.h>
namespace anof::http {
/// 生成复制成功的创建响应，位置头指向新节点。
Result<JsonResponse> copiedNodeResponse(const NodeDetails&, RequestId);
/// 用恢复后的节点生成位置和条件标签。
Result<JsonResponse> restoredNodeResponse(const NodeDetails&, RequestId);
/// 返回回收站条目及历史路径，位置头指向回收站详情。
Result<JsonResponse> trashedNodeResponse(const TrashView&, RequestId);
}  // namespace anof::http
