// 定义磁盘任务的线程选择、清理容量和完成通知。

#pragma once

#include <anof/application/ports/TaskDispatcher.h>
#include <anof/application/ports/TransferFileStore.h>

#include <functional>
#include <memory>

namespace muduox::net {
class EventLoop;
}
namespace anof::runtime {
/// 分开限制普通和清理排队容量，避免满载时无法关闭句柄。
struct DiskExecutorOptions {
    std::size_t normalPending = 256;
    std::size_t cleanupPending = 8;
};

/// 区分等待、执行和未交付的磁盘任务，停止以线程实际退出为准。
struct DiskExecutorSnapshot {
    std::size_t pending, running, outstanding;
    bool ready, stopped;
};

/// 将文件读写和清理操作分派给两个磁盘线程，单独预留清理容量，避免普通队列满时无法关闭文件。
/// 工厂和存储对象在线程内创建和销毁。协调器串行移交独占句柄，不能让两个任务同时访问。
class DiskExecutor {
public:
    /// 每条工作线程各自创建存储适配器，不能跨线程共享打开的句柄。
    using Factory = std::function<Result<std::unique_ptr<TransferFileStore>>()>;

    /// 只在指定磁盘线程内借用存储接口，不能保留引用到回调阶段。
    using Operation = std::function<Result<void>(TransferFileStore&)>;

    /// 向所属循环汇报两条工作线程的初始化结果。
    using Started = std::function<void(Result<void>)>;

    /// 所有磁盘工作和线程退出后通知所属循环。
    using Stopped = std::function<void()>;

    /// 按给定容量准备任务队列，调用 start 后才在各工作线程创建适配器。
    explicit DiskExecutor(muduox::net::EventLoop&, DiskExecutorOptions = {});
    ~DiskExecutor();
    DiskExecutor(const DiskExecutor&) = delete;
    DiskExecutor& operator=(const DiskExecutor&) = delete;

    /// 启动固定的两条工作线程，任一路初始化失败也须等待收尾。
    Result<void> start(Factory, Started, Stopped);

    /// 按 lane 选择线程，同一文件的相关操作须保持线程一致。
    /// 清理工作使用预留容量，同步拒绝时不会再收到结果。
    TaskSubmission submit(Operation, Completion<void>, bool cleanup = false, std::size_t lane = 0);

    /// 停止接纳；已接纳任务仍执行并交付。协调器须先停止生产并退休跨阶段工作。
    void requestStop();

    /// 读取任务计数和停止状态，供协调器判断能否继续排空。
    DiskExecutorSnapshot snapshot() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}  // namespace anof::runtime
