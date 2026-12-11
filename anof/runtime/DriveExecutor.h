#pragma once
#include <anof/application/ports/DriveDispatcher.h>
#include <anof/application/ports/BatchDispatcher.h>
#include <anof/runtime/MetadataExecutor.h>
namespace anof::runtime {
// 单owner loop；复用metadata队列，不增加等待队列。析构前必须等metadata完成退休。
class DriveExecutor final : public DriveDispatcher, public DriveBatchDispatcher {
public:
    using BatchNow = std::function<std::chrono::steady_clock::time_point()>;  // metadata worker
    DriveExecutor(muduox::net::EventLoop&, MetadataExecutor&, std::size_t maxInFlight = 128,
                  BatchNow batchNow = std::chrono::steady_clock::now);
    ~DriveExecutor() override;
    DriveExecutor(const DriveExecutor&) = delete;
    DriveExecutor& operator=(const DriveExecutor&) = delete;
    void requestStop();
    bool stopped() const;
    std::size_t outstanding() const;
    TaskSubmission submit(RequestContext, MoveNodesBatch, Completion<BatchReply<NodeId>>) override;
    TaskSubmission submit(RequestContext, TrashNodesBatch, Completion<BatchReply<NodeId, TrashId>>) override;
    TaskSubmission submit(RequestContext, RestoreTrashBatch, Completion<BatchReply<TrashId, NodeId>>) override;
    TaskSubmission submit(RequestContext, PurgeTrashBatch, Completion<BatchReply<TrashId>>) override;
    TaskSubmission submit(RequestContext, UpdateNodeCommand, Completion<NodeDetails>) override;
    TaskSubmission submit(RequestContext, CopyNodeCommand, Completion<NodeDetails>) override;
    TaskSubmission submit(RequestContext, TrashNodeCommand, Completion<TrashView>) override;
    TaskSubmission submit(RequestContext, PurgeTrashCommand, Completion<void>) override;

private:
    template <class C, class T>
    TaskSubmission enqueue(RequestContext, C, Completion<T>);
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
