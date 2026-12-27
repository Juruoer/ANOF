// 定义实例装配层使用的调度状态和 HTTP 生命周期通知。

#pragma once

#include <anof/runtime/MetadataExecutor.h>

namespace anof::runtime {

/// 区分启动中、对外就绪、排空和不可重启的终止状态。
enum class RuntimeState { Starting,
                          Ready,
                          Stopping,
                          Stopped };

/// 协调元数据执行器与 HTTP 的就绪、停止状态，决定何时允许接纳请求。
/// InstanceServer 持有实例和 HTTP 服务，在准备实例后调用 start，启动监听成功后调用 markHttpStarted。
class AnofRuntime {
public:
    /// 借用所属循环并创建元数据执行器，工作线程由 start 显式启动。
    explicit AnofRuntime(muduox::net::EventLoop& loop, MetadataExecutorOptions options = {});
    // 已启动时须先到 Stopped；只能在自身回调之外销毁，loop 必须继续存活。
    ~AnofRuntime();
    AnofRuntime(const AnofRuntime&) = delete;
    AnofRuntime& operator=(const AnofRuntime&) = delete;

    /// 启动元数据线程，异步成功只表示可以继续准备 HTTP。
    Result<void> start(MetadataExecutor::Factory factory, MetadataExecutor::Started metadataStarted = {},
                       MetadataExecutor::Stopped stopped = {});

    /// 监听成功后在所属循环调用，停止已开始时拒绝重新就绪。
    bool markHttpStarted();

    /// 关闭元数据准入，HTTP 的停止及清理完成通知由调用方负责。
    void requestStop();

    /// 仅在停机期间确认一次 HTTP 清理完成，重复或过早通知返回假。
    bool markHttpStopped();
    RuntimeState state() const;

    /// 仅当两侧启动完成且尚未请求停止时允许接纳。
    bool ready() const;

    /// 借用创建目录的调度入口，不能超过运行时寿命。
    CreateDirectoryDispatcher& dispatcher();

    /// 借用共享工作队列，派生执行器必须先于它停止。
    MetadataExecutor& metadataExecutor() { return metadata_; }

    /// 读取待处理和未交付的任务数，不能用队列为空判定线程退出。
    MetadataExecutorSnapshot metadataSnapshot() const;

    /// 返回运行时捕获的通知异常次数。
    std::size_t notificationExceptions() const;

private:
    /// 在 HTTP 与元数据均停止后交付唯一的停止通知。
    void finishIfStopped();
    muduox::net::EventLoop& loop_;
    MetadataExecutor metadata_;
    RuntimeState state_ = RuntimeState::Starting;
    bool started_ = false;
    bool metadataReady_ = false;
    bool metadataStopped_ = false;
    bool httpStarted_ = false;
    bool httpStopped_ = false;
    MetadataExecutor::Stopped onStopped_;
    std::size_t notificationExceptions_ = 0;
};

}  // namespace anof::runtime
