#pragma once
#include <cstdint>

namespace anof {
// 当前数据契约；初始化、维护计划和备份清单共享，不表示支持旧版本迁移。
inline constexpr std::int64_t kInstanceSchemaVersion = 11;
inline constexpr std::int64_t kInstanceFormatVersion = 11;
}  // namespace anof
