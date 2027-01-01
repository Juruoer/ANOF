// 区分请求头中的借用令牌、可投递的会话摘要及 JSON 媒体要求。

#pragma once

#include <anof/application/ports/SessionTokenCodec.h>
#include <anof/transport/http/JsonResponse.h>
#include <muduox/net/http/HttpHeaders.h>

#include <optional>
#include <variant>

namespace anof::http {

/// 表示会话 Cookie 的值、缺失或协议错误。值视图借用请求头，不得跨异步边界保存。
using CookieSession = std::variant<std::optional<std::string_view>, ProtocolError>;
/// 按账户 Cookie 相同的歧义检查提取分享凭据，返回视图只在请求头存活期间有效。
CookieSession readShareCookie(const muduox::net::HttpHeaders&);
/// 从请求头提取会话 Cookie，同时检查全部 Cookie 名和值。
/// 缺少会话返回空选项，格式歧义单独报错，视图随请求头失效。
CookieSession readCookieSession(const muduox::net::HttpHeaders&);
/// 可跨异步边界传递的摘要和来源模式，不代表会话仍有效。
struct RequestCredentials {
    SessionDigest digest;
    CredentialMode mode;
};
/// 检查公开入口携带的可选账户凭据，只验证格式和歧义，不生成摘要或查询会话。
std::optional<ProtocolError> validateOptionalCredentials(const muduox::net::HttpHeaders&);
/// 要求唯一的会话 Cookie 或 Bearer，成功只保留摘要，授权留给应用。
std::variant<RequestCredentials, ProtocolError> readRequestCredentials(const muduox::net::HttpHeaders& headers,
                                                                       const SessionTokenCodec& codec);
/// 检查 JSON 请求的媒体类型、字符集和内容编码。仅允许可选的 UTF-8 字符集和恒等编码，区分头歧义与不支持的媒体。
std::optional<ProtocolError> validateJsonContentHeaders(const muduox::net::HttpHeaders& headers);

}  // namespace anof::http
