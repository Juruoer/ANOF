// 定义管理员账户详情与额度表示，区分写入额度的冲突语义。

#pragma once

#include <anof/application/identity/AccountCommands.h>
#include <anof/transport/http/IdentityResponse.h>

namespace anof::http {
/// 编码用户及私有空间标识，标签取用户版本。
Result<JsonResponse> adminUserResponse(const AdminUserView& user, RequestId requestId);
/// 按空间或贡献范围生成对应的强标签和用量快照。
Result<JsonResponse> managedQuotaResponse(const ManagedQuota& quota, RequestId requestId);
/// 将额度上限低于既有占用的写入错误映射为冲突。此映射只用于额度 PUT。
ProtocolError quotaUpdateError(ErrorCode code);
}  // namespace anof::http
