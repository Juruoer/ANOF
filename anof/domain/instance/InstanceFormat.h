// 集中定义实例和数据库格式，以及备份、检查报告和修复计划的格式版本。

#pragma once
#include <cstdint>

namespace anof {
// 实例标记、SQLite 和内容存储使用同一版格式。
inline constexpr std::int64_t kContentSchemaVersion = 14, kContentInstanceFormat = 14;
inline constexpr int kContentBackupFormat = 3, kContentPlanFormat = 2, kContentReportFormat = 2;
// 当前数据契约；初始化、维护计划和备份清单共享，不表示支持旧版本迁移。
inline constexpr std::int64_t kInstanceSchemaVersion = kContentSchemaVersion;
inline constexpr std::int64_t kInstanceFormatVersion = kContentInstanceFormat;
}  // namespace anof
