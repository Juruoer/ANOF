// 提供用户、空间、节点和邀请的响应转换，隔离令牌的交付方式。

#pragma once
#include <anof/application/identity/IdentityCommands.h>
#include <anof/application/ports/InviteHistoryDispatcher.h>
#include <anof/application/ports/ServerInfo.h>
#include <anof/application/ports/SessionManagementDispatcher.h>
#include <anof/transport/http/JsonResponse.h>

namespace anof::http {
/// 限制整份身份响应正文的字节数，writer 每次可接受的块大小另有限制。
inline constexpr std::size_t kMaxIdentityResponseBytes = 512 * 1024;
/// 构造注册成功的用户表示，不签发会话。
Result<JsonResponse> registeredUserResponse(const UserProfile& user, RequestId requestId);
/// 用同一用户快照生成档案和条件标签。
Result<JsonResponse> userProfileResponse(const UserProfile& user, RequestId requestId);
/// 在本人档案中加入实例标识，版本仍取自用户。
Result<JsonResponse> currentUserResponse(const CurrentUserView&, RequestId);
/// 仅发布装配时提供的能力与 HTTP API 主版本，不含实例及身份信息。
JsonResponse serverInfoResponse(ServerInfo, RequestId);
/// 按授权快照顺序编码有效登录。列表不完整、顺序或当前标记异常时拒绝生成成功响应。
Result<JsonResponse> sessionListResponse(const ActiveSessionList&, RequestId);
/// 只通过安全 Cookie 交付令牌，按响应生成时刻 now 计算剩余整秒。
Result<JsonResponse> cookieLoginResponse(LoginResult, RequestId, UtcTime now);
/// 把登录结果编码为包含 Bearer 令牌的响应。调用方须在发送结束或取消时清理含明文的正文。
Result<JsonResponse> loginResponse(LoginResult result, RequestId requestId);
/// 生成含邀请码的创建回执，发送结束后须清理正文。
Result<JsonResponse> createdInviteResponse(CreatedInvite result, RequestId requestId);
/// 将已授权的邀请回看结果编码为含原码的响应，发送结束或取消时须清理正文。
Result<JsonResponse> revealedInviteResponse(RevealedInvite result, RequestId requestId);
/// 生成带请求标识的空成功响应。
JsonResponse noContentResponse(RequestId requestId);
/// 检查空间类别和额度关联，输出当前会话可见的空间。
Result<JsonResponse> spacesResponse(const std::vector<SpaceView>& spaces, RequestId requestId);
/// 从节点快照生成详情和对应的强标签。
Result<JsonResponse> nodeResponse(const NodeDetails& node, RequestId requestId);
}  // namespace anof::http
