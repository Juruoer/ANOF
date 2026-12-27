// 提供离线计划输入和维护报告的结构化输出接口。

#pragma once
#include <anof/domain/maintenance/MaintenanceValues.h>

#include <nlohmann/json.hpp>
namespace anof::app {
/// 外部计划格式：严格键集合、规范字符串数量/ID、UTF-8、深度和字节上限。
Result<MaintenancePlan> parseMaintenancePlan(std::string_view);

/// 导出可供后续执行的计划，保留动作顺序和来源指纹。
nlohmann::json maintenancePlanData(const MaintenancePlan&);

/// 编码单条检查发现，不将资源标识解释成系统路径。
nlohmann::json maintenanceFindingData(const MaintenanceFinding&);

/// 汇总检查结论，并保留检查是否完整的标志。
nlohmann::json maintenanceSummaryData(const MaintenanceReport&);
}  // namespace anof::app
