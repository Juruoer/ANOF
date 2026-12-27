// 约定备份文件的严格 JSON 解析和类型化字段映射。

#pragma once
#include <anof/application/ports/ContentMaintenance.h>
#include <anof/domain/maintenance/MaintenanceValues.h>

#include <nlohmann/json.hpp>
namespace anof::infrastructure::storage::maintenance {
/// 只用于备份边界的中间表示，访问前仍需校验具体字段。
using Json = nlohmann::json;
/// 按字节和嵌套深度限制输入，拒绝重复键及字节序标记。
Result<Json> parseStrict(std::string_view, std::size_t);
/// 编码备份清单，保留数据库、索引和内容绑定证据。
Json encode(const BackupManifest&);
/// 按清单的严格字段集合和格式版本读取备份身份。
Result<BackupManifest> manifest(const Json&);
/// 编码含存储文件证据的内容索引项。
Json encode(const BackupContent&);
/// 按清单绑定解码并核对内容索引项。
Result<BackupContent> entry(const Json&, const BackupManifest&);
/// 编码对象的标识、存储键、原文长度和摘要。
Json encode(const Blob&);
/// 核对对象标识与存储键的一致性。
Result<Blob> object(const Json&);
}  // namespace anof::infrastructure::storage::maintenance
