// 约定完成队列的唤醒、分批消费和空闲通知。

#pragma once

#include <cstddef>
#include <functional>
#include <memory>

namespace muduox::net {
class EventLoop;
}

namespace anof::runtime {

/// 把工作线程的多次完成通知合并为事件循环上的唤醒，驱动执行器分批交付结果。
/// 结果和预留容量仍由执行器持有，唤醒空闲不能用作工作线程退出的依据。
class CompletionPump {
public:
    /// 在所属循环消费一批结果，返回是否仍有积压，不能抛出异常。
    using Drain = std::function<bool()>;

    /// 最后一批退出且没有新通知时调用，不能抛出异常。
    using Idle = std::function<void()>;

    /// 向所属循环投递一次唤醒，测试可替换它模拟投递异常。
    using Post = std::function<void(std::function<void()>)>;

    /// 默认使用 loop.queueInLoop。注入 Post 必须跨线程安全、只延后投递；
    /// 抛异常必须意味着尚未接纳回调。仅测试故障注入需要替换。
    CompletionPump(muduox::net::EventLoop& loop, Drain drain, Idle idle, Post post = {});
    ~CompletionPump();
    CompletionPump(const CompletionPump&) = delete;
    CompletionPump& operator=(const CompletionPump&) = delete;

    /// 任意线程均可合并唤醒，调用方须保证对象在最后一次通知返回前存活。
    void notify() noexcept;

    /// 只在所属循环检查唤醒状态，空闲不代表工作线程已退出。
    bool idle() const;

    /// 统计投递失败次数，待交付结果仍由队列保留。
    std::size_t postFailures() const;

private:
    struct State;
    std::shared_ptr<State> state_;
};

}  // namespace anof::runtime
