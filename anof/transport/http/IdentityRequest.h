// 把身份与邀请请求转换为自有命令，并提供无正文路由的两阶段检查。

#pragma once
#include <anof/application/identity/IdentityCommands.h>
#include <anof/application/ports/InviteHistoryDispatcher.h>
#include <anof/transport/http/JsonResponse.h>
#include <muduox/net/http/HttpHeaders.h>
#include <muduox/net/http/HttpRequestMetadata.h>

#include <optional>
#include <string_view>
#include <variant>

namespace anof::http {
/// 同步转换的结果。
/// 协议错误可直接响应，成功值仍需交给相应业务检查。
template <typename T>
using Parsed = std::variant<T, ProtocolError>;

/// 保存注册命令和供入口复核的凭据模式。
/// 命令持有从正文解析出的数据，密码和邀请码只能移动。
struct RegistrationRequest {
    RegisterCommand command;
    CredentialMode mode;
};
/// 校验注册所需的身份字段和邀请码，未指定凭据模式时使用 Bearer。
Parsed<RegistrationRequest> parseRegisterJson(std::string_view body, AuthenticationSource source);
/// 构造带限流来源的登录命令。正文须明确选择 Bearer 或 Cookie 模式。
Parsed<LoginCommand> parseLoginJson(std::string_view body, AuthenticationSource source);
/// 将可选次数和有效秒数限制在领域范围内。
Parsed<CreateInviteCommand> parseCreateInviteJson(std::string_view body);
/// 将路径标识转换为单节点查询，不判断可见性。
Parsed<GetNodeCommand> parseGetNode(std::string_view id);
/// 根据路径中的邀请标识构造原码回看命令，请求正文须为空对象。
Parsed<RevealInviteCommand> parseRevealInvite(std::string_view body, InviteId id);
/// 构造邀请历史隐藏命令，拒绝反向操作。
Parsed<HideInviteCommand> parseHideInvite(std::string_view body, InviteId id);
/// 解析撤销目标，保留业务层判断重复撤销的机会。
Parsed<RevokeInviteCommand> parseRevokeInvite(std::string_view id);

/// 拒绝授权头并检查 Cookie 结构，具体登录模式仍需结合正文判断。
std::optional<ProtocolError> validateAnonymousCredentials(const muduox::net::HttpHeaders& headers);
/// 检查无正文请求的定界头。收体时仍须拒绝实际正文和尾部字段并关闭连接。
std::optional<ProtocolError> validateBodylessHeaders(const muduox::net::HttpHeaders& headers);
/// 完整输入到达后拒绝任何正文或尾部字段。
std::optional<ProtocolError> validateBodylessContent(std::string_view body, const muduox::net::HttpHeaders& trailers);
/// 校验查询语法并拒绝参数，不把无效转义当作空查询。
std::optional<ProtocolError> validateNoQuery(std::string_view query);
/// 从连接元数据提取限流来源，返回独立值。此函数不读取代理转发头。
Parsed<AuthenticationSource> readAuthenticationSource(const muduox::net::HttpRequestMetadata& metadata);
}  // namespace anof::http
