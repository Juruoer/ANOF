// 解析账户写条件、凭据变更和两种额度请求。

#pragma once

#include <anof/application/identity/AccountCommands.h>
#include <anof/application/ports/AdminResourceDispatcher.h>
#include <anof/transport/http/IdentityRequest.h>

namespace anof::http {
/// 从 If-Match 解析注册默认额度的专用强标签，保留绑定供应用比较。
Parsed<QuotaDefaultsTag> parseQuotaDefaultsCondition(const muduox::net::HttpHeaders& headers);
/// 构造注册默认额度更新命令。私有空间和公共贡献两组额度都须完整，节点数须为正。
Parsed<SetQuotaDefaults> parseQuotaDefaultsJson(std::string_view body, QuotaDefaultsTag expected);
/// 解析单个账户或额度强标签，供单项与批量操作共享。
Parsed<AccountCondition> parseAccountTag(std::string_view);
/// 从 If-Match 读取账户或额度条件，分别报告缺少条件与重复或非法条件。
Parsed<AccountCondition> parseAccountCondition(const muduox::net::HttpHeaders& headers);
/// 将路径中的用户 ID 转为管理查询。
Parsed<GetUserCommand> parseGetUser(std::string_view id);
/// 把路径标识转换为额度范围。省略用户时指向空间额度，指定用户时指向其公共贡献。
Parsed<QuotaScope> parseQuotaScope(std::string_view spaceId, std::optional<std::string_view> userId = std::nullopt);
/// 构造本人显示名更新命令，保留原条件供应用授权后比较。正文只允许新的显示名。
Parsed<UpdateDisplayNameCommand> parseUpdateDisplayNameJson(std::string_view body, AccountCondition expected);
/// 将两份密码移入命令，并携带限流来源。
Parsed<ChangePasswordCommand> parseChangePasswordJson(std::string_view body, AccountCondition expected, AuthenticationSource source);
/// 保留显式启停值，能否操作目标由应用判断。
Parsed<SetUserEnabledCommand> parseSetUserEnabledJson(std::string_view body, UserId id, AccountCondition expected);
/// 按路由确定额度范围，完整替换字节与节点上限。
Parsed<SetQuotaLimitCommand> parseSetQuotaLimitJson(std::string_view body, QuotaScope scope, AccountCondition expected);
}  // namespace anof::http
