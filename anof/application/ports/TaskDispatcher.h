// 定义异步任务的接纳结果、启动前取消和最终通知。

#pragma once

#include <anof/core/Result.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <variant>

namespace anof {
/// 表明启动前取消是否抢在执行或结束之前生效。
enum class CancelBeforeStartResult { Cancelled,
                                     AlreadyRunning,
                                     AlreadyTerminal };

/// 供提交者尝试撤销排队任务，销毁句柄不会终止工作。
class TaskHandle {
public:
    virtual ~TaskHandle() = default;

    /// 与阶段执行原子竞争；不终止运行事务。销毁句柄不隐式取消，不代表完成名额已归还。
    virtual CancelBeforeStartResult cancelBeforeStart() noexcept = 0;
    virtual std::uint64_t id() const noexcept = 0;
};

/// 已经接纳但未开始执行，仍通过原完成回调交付。
struct CancelledBeforeStart {};

/// 提交方取得取消句柄，业务结果稍后交付。
struct AcceptedTask {
    std::unique_ptr<TaskHandle> handle;
};

/// 同步拒绝的原因，调用方无需再等待完成通知。
enum class SubmitError { QueueFull,
                         Stopping,
                         InternalError,
                         RateLimited };

/// 拒绝时不交付完成通知。接纳后即使启动前取消，也要通过原回调交付最终结果。
using TaskSubmission = std::variant<AcceptedTask, SubmitError>;

/// 按任务标识关联最终结果，区分启动前取消与执行后失败。
template <typename T>
struct TaskCompletion {
    std::uint64_t taskId;
    std::variant<Result<T>, CancelledBeforeStart> outcome;
};

/// 接收一次已接纳任务的最终通知，捕获对象须能安全跨越异步等待。
template <typename T>
using Completion = std::function<void(TaskCompletion<T>)>;
}  // namespace anof
