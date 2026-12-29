// 约定监听前的回收恢复与运行期间的巡检如何共用执行资源。

#pragma once
#include <anof/runtime/BlobAccessRegistry.h>
#include <anof/runtime/DiskExecutor.h>
#include <anof/runtime/MetadataExecutor.h>
namespace anof::runtime {
/// 调度回收站到期清理和无引用对象回收，复用元数据与磁盘线程，在两者之间串行推进删除。
/// 每轮分别处理至多 16 个到期项、16 个新回收项和 16 个重试项。
class MaintenanceExecutor {
public:
    /// 与下载共用同一对象登记表，两个执行器和登记表须覆盖回收链的整个生命周期。
    MaintenanceExecutor(muduox::net::EventLoop&, MetadataExecutor&, DiskExecutor&, BlobAccessRegistry&);
    ~MaintenanceExecutor();

    /// 监听前继续已标记删除的对象，完成结果决定是否允许启动。
    void recover(std::function<void(Result<void>)>);

    /// 恢复成功后立即调度分享清理，之后每 60 秒与磁盘维护分别推进。
    void start();

    /// 每 60 秒或由测试显式触发一轮有界清理，前一轮未结束时不重叠。
    void tick();

    /// 停止新的巡检，保留在途回收依赖直到通知完成。
    void requestStop(std::function<void()>);
    bool stopped() const;
    bool busy() const;

    /// 报告当前是否因维护失败而暂停后续调度。
    bool paused() const;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};
}  // namespace anof::runtime
