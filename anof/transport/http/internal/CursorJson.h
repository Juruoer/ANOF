// 复用列表与审计分页的签名封装。各调用者独立声明载荷版本和字段集合。
#pragma once
#include <anof/application/ports/CursorAuthenticator.h>

#include <nlohmann/json.hpp>
#include <set>
#include <string>
#include <string_view>

namespace anof::http::internal {
/// 对有界 JSON 原文签名，返回无填充 base64url 载荷和标签。
Result<std::string> signCursor(const nlohmann::json&, const CursorAuthenticator&);
/// 先认证原始字节，再检查版本、完整键集与整数页长。拒绝重复字段和嵌套对象。
Result<nlohmann::json> readCursor(std::string_view, const CursorAuthenticator&, const std::set<std::string>& names,
                                  int version = 2);
}  // namespace anof::http::internal
