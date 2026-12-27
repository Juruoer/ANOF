// 为各类表示统一设置响应头、序列化上限与公开错误码。

#pragma once

#include <anof/transport/http/JsonResponse.h>

#include <nlohmann/json.hpp>

namespace anof::http::internal {
/// 返回静态错误码，可在逐项失败结果中复用。
const char* wireErrorCode(ProtocolError);
/// 将对象编码为 JSON 响应并设置请求标识和缓存策略。
/// 状态码不受支持时抛出 invalid_argument，编码后的正文超过 limit 字节时抛出 length_error。
JsonResponse jsonResponse(int status, const char* reason, RequestId requestId, const nlohmann::json& body, std::size_t limit = kMaxJsonBytes);
}  // namespace anof::http::internal
