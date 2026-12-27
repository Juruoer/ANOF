// 模拟批次按顺序执行并在指定项目后停止。

#pragma once

#include <anof/core/Result.h>

#include <chrono>
#include <functional>
#include <vector>

namespace anof::testing {
/// 每个回调对应一次实际提交，可在返回前撤销会话、改密、推进单调时钟或注入未知提交。
/// started 使测试能发现越过停止边界的额外写入。
struct BatchExecutionFixture {
    std::chrono::steady_clock::time_point now{};
    std::vector<std::function<Result<void>()>> commits;
    std::size_t started = 0;

    /// 推进一项模拟提交，供测试在相邻提交之间请求停止。
    Result<void> commitNext() {
        const auto index = started++;
        return commits.at(index)();
    }
};
}  // namespace anof::testing
