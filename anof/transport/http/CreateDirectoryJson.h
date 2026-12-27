// 把创建目录的 JSON 转为独立命令或协议错误。

#pragma once

#include <anof/transport/http/JsonResponse.h>

#include <string_view>
#include <variant>

namespace anof::http {

/// 区分可投递的创建参数和无需进入业务层的错误。
using CreateDirectoryJsonResult = std::variant<CreateDirectoryCommand, ProtocolError>;
/// 把目录创建请求解析为可投递的命令或协议错误。成功后命令不依赖接收缓冲。
CreateDirectoryJsonResult parseCreateDirectoryJson(std::string_view body);

}  // namespace anof::http
