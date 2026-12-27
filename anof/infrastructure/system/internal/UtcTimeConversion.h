// 提供独立于取时操作的时间精度转换。

#pragma once

#include <anof/core/Clock.h>

namespace anof::infrastructure::system::detail {

/// 将系统时间点向下取整到 Unix 纪元微秒，包含纪元前的时间点。
UtcTime toUtcTime(std::chrono::system_clock::time_point time) noexcept;

}  // namespace anof::infrastructure::system::detail
