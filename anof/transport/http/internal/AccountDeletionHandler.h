// 连接本人注销、管理员代办和注销进度查询。

#pragma once

#include <anof/application/ports/AccountDeletionDispatcher.h>
#include <muduox/net/http/HttpServer.h>

#include <nlohmann/json_fwd.hpp>

namespace anof::http::internal {
/// 校验任务描述并按是否为受理回执选择允许的字段。
Result<nlohmann::json> deletionStatusJson(const AccountDeletionStatus&, bool accepted);
/// 为账户注销申请或进度查询建立异步处理流程。
/// 仅本人发起注销时省略 target，管理员代办和查询进度都须传入路径中的用户标识。
muduox::net::HttpRequestDecision accountDeletionDecision(const muduox::net::HttpRequest&, RequestContext,
                                                         std::optional<UserId> target, AuthenticationSource,
                                                         AccountDeletionDispatcher&,
                                                         const std::function<bool()>& ready);
}  // namespace anof::http::internal
