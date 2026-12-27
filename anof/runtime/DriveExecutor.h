// 提供单项和批量文件管理共用的调度入口。

#pragma once
#include <anof/application/ports/BatchDispatcher.h>
#include <anof/application/ports/DriveDispatcher.h>
#include <anof/runtime/MetadataExecutor.h>
namespace anof::runtime {
/// 调度单项和批量文件管理操作，按目标逐项推进批次并汇总结果。
/// 仅在所属事件循环提交和停止。直接复用元数据队列，析构前须等已接纳任务完成并释放名额。
class DriveExecutor final : public DriveDispatcher, public DriveBatchDispatcher {
public:
    /// 为批次预算提供单调时间，测试可控制下一项开始的时刻。
    using BatchNow = std::function<std::chrono::steady_clock::time_point()>;  // metadata worker

    /// 单项和批量请求共享在途上限，批次时钟在元数据线程调用。
    DriveExecutor(muduox::net::EventLoop&, MetadataExecutor&, std::size_t maxInFlight = 128,
                  BatchNow batchNow = std::chrono::steady_clock::now);
    ~DriveExecutor() override;
    DriveExecutor(const DriveExecutor&) = delete;
    DriveExecutor& operator=(const DriveExecutor&) = delete;

    /// 停止新命令进入，批次仍需交付已执行部分的结果。
    void requestStop();

    /// 确认停止请求和所有已接纳命令均已收尾。
    bool stopped() const;

    /// 统计仍占用名额的命令，一个批次只占一项。
    std::size_t outstanding() const;

    /// 将各节点移到同一父目录，分别返回执行结果。
    TaskSubmission submit(RequestContext, MoveNodesBatch, Completion<BatchReply<NodeId>>) override;

    /// 逐项把节点及其子树送入回收站。
    TaskSubmission submit(RequestContext, TrashNodesBatch, Completion<BatchReply<NodeId, TrashId>>) override;

    /// 逐项尝试恢复到原位置。
    TaskSubmission submit(RequestContext, RestoreTrashBatch, Completion<BatchReply<TrashId, NodeId>>) override;

    /// 逐项永久清除回收记录对应的子树。
    TaskSubmission submit(RequestContext, PurgeTrashBatch, Completion<BatchReply<TrashId>>) override;

    /// 按节点版本移动或重命名，未指定的部分保持原值。
    TaskSubmission submit(RequestContext, UpdateNodeCommand, Completion<NodeDetails>) override;

    /// 将源文件或整棵目录树复制到目标空间的指定位置。
    TaskSubmission submit(RequestContext, CopyNodeCommand, Completion<NodeDetails>) override;

    /// 按节点版本移入回收站。
    TaskSubmission submit(RequestContext, TrashNodeCommand, Completion<TrashView>) override;

    /// 按回收记录版本永久清除子树。
    TaskSubmission submit(RequestContext, PurgeTrashCommand, Completion<void>) override;

private:
    /// 提交单项树变更，事务与审计由元数据线程执行。
    template <class C, class T>
    TaskSubmission enqueue(RequestContext, C, Completion<T>);

    /// 分项提交事务，在两项之间检查停止信号和剩余预算。
    template <typename C, typename Id, typename Success>
    TaskSubmission enqueueBatch(RequestContext, C, Completion<BatchReply<Id, Success>>);
    BatchNow batchNow_;
    BatchStopSignal shutdown_;
    muduox::net::EventLoop& loop_;
    MetadataExecutor& metadata_;
    const std::size_t limit_;
    std::size_t outstanding_ = 0;
    bool stopping_ = false;
};
}  // namespace anof::runtime
