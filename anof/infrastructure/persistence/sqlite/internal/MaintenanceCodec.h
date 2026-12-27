// 定义维护运行记录的持久化表示转换。

#pragma once
#include <anof/domain/maintenance/MaintenanceValues.h>

#include <nlohmann/json.hpp>
namespace anof::infrastructure::sqlite::maintenance {
/// 表示维护动作的持久化 JSON 字段，不能直接用于解析外部计划或清单。
using Json = nlohmann::json;
/// 编码文件身份和变更时间等原始观察证据。
Json encode(const FileEvidence&);
/// 还原文件属性，类型错误由上层读取器处理。
FileEvidence fileEvidence(const Json&);
/// 为各类动作保留区分载荷所需的标签。
Json encode(const MaintenanceActionPayload&);
/// 按动作标签恢复对应参数，未知类别不能继续。
MaintenanceActionPayload payload(const Json&);
/// 记录执行结果及其所属的运行和动作。
Json encode(const MaintenanceActionEvidence&);
/// 还原动作回执，供修复重入时与持久意图比较。
MaintenanceActionEvidence evidence(const Json&);
/// 编码隔离来源、去向和持有状态。
Json encode(const QuarantineEntry&);
/// 解码原始及移动后的隔离证据。
QuarantineEntry quarantine(const Json&);
}  // namespace anof::infrastructure::sqlite::maintenance
