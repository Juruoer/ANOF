// 共享节点详情和分页条目的字段约束。

#pragma once
#include <anof/domain/drive/NodeDetails.h>

#include <nlohmann/json.hpp>
namespace anof::http::internal {
/// 核对节点类型与文件字段后生成独立对象。
Result<nlohmann::json> nodeJson(const NodeDetails&);
}  // namespace anof::http::internal
