// 定义上传各阶段的响应和存储预算回执。

#pragma once
#include <anof/application/ports/TransferDispatcher.h>
#include <anof/transport/http/JsonResponse.h>
namespace anof::http {
/// 在传输路径将存储不足映射为服务不可用，其余沿用公共分类。
ProtocolError transferError(ErrorCode);
/// 生成上传详情的 HEAD 响应，成功时只给上传头并省略正文长度。
Result<JsonResponse> uploadHeadResponse(const UploadView&, RequestId);
/// 编码创建上传的回执，区分新登记、已有记录和创建中，只有新登记携带位置。
Result<JsonResponse> uploadCreatedResponse(const UploadCreated&, RequestId);
/// 编码上传完成回执。已发布时返回完成表示，异步受理后仍需查询终态。
Result<JsonResponse> uploadCompleteResponse(const UploadCompletionAccepted&, RequestId);
/// 编码实例存储预算和磁盘采样结果，核对各项计量的关系。强标签只绑定预算账本。
Result<JsonResponse> storageResponse(const StorageView&, RequestId);
/// 只用已确认的偏移生成无正文成功回执。
JsonResponse patchResponse(UploadOffset, RequestId);
/// 构造 PATCH 偏移冲突响应，仅公开授权后取得的当前偏移。
JsonResponse patchConflictResponse(PatchOffsetConflict, RequestId);
}  // namespace anof::http
