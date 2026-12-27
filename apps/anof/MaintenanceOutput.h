// 定义维护结果及失败阶段的对外表示。

#pragma once
#include <anof/application/ports/MaintenanceResult.h>

#include <nlohmann/json.hpp>

namespace anof::app {
/// 本地运维结果可包含报告、计划和备份的文件路径。
int maintenanceExitCode(const MaintenanceFailure&) noexcept;

/// 返回可供脚本识别的稳定错误名称。
const char* maintenanceErrorName(MaintenanceError) noexcept;

/// 标识失败时正在执行的维护阶段。
const char* maintenanceStageName(MaintenanceStage) noexcept;

/// 区分尚未开始、已有确认效果和结果未知。
const char* maintenanceOutcomeName(MaintenanceOutcome) noexcept;

/// 将检查结论转换为报告字段。
const char* maintenanceStatusName(MaintenanceReportStatus) noexcept;

/// 保留本地诊断所需的阶段、操作身份及现场位置。
nlohmann::json maintenanceFailureData(const MaintenanceFailure&);
}  // namespace anof::app
