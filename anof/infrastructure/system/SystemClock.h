// 提供应用端口使用的 UTC 微秒时钟。

#pragma once

#include <anof/core/Clock.h>
#include <anof/core/Result.h>

#include <memory>

namespace anof::infrastructure::system {

/// 创建读取 UTC 墙上时间的时钟。读数为 Unix 纪元微秒，纪元前后均向下取整。
/// 墙上时间允许回退。可报告的构造失败返回 InternalError。
/// 由元数据 worker 构造、使用并销毁，不依赖 runtime 类型。
Result<std::unique_ptr<Clock>> makeSystemClock();

}  // namespace anof::infrastructure::system
