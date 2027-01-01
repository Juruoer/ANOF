// 共享用户标签、公开档案与配额快照的线上表示。

#pragma once
#include <anof/application/identity/IdentityCommands.h>

#include <nlohmann/json.hpp>

namespace anof::http::internal {
/// 将已核实的登录来源编码为三个公开字段。已注销账户的事件可传空来源。
Result<nlohmann::json> originJson(const std::optional<LoginOrigin>&);
/// 根据用户标识和档案版本生成账户响应使用的强标签。
std::string userTag(const UserProfile& user);
/// 校验身份字段、角色和时间，拒绝输出不完整档案。
Result<nlohmann::json> userJson(const UserProfile& user);
/// 分别编码上限、使用量和预留量。
nlohmann::json quotaJson(const QuotaSnapshot& quota);
}  // namespace anof::http::internal
