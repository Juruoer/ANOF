#include <anof/application/batch/BatchProgress.h>
#include <anof/application/browse/BrowseService.h>
#include <anof/application/drive/DriveService.h>
#include <anof/runtime/DriveExecutor.h>
#include <muduox/net/EventLoop.h>

namespace anof::runtime {
namespace {
Result<std::monostate> writeItem(DriveService& drive, BrowseService&, const RequestContext& ctx, const Principal& actor,
                                 const MoveNodesBatch& command, std::size_t index) {
    const auto& item = command.targets.items()[index];
    auto moved = drive.execute(ctx, UpdateNodeCommand{ item.id, item.expected, command.parent, {} }, &actor);
    if (!moved) return moved.error();
    return std::monostate{};
}
Result<TrashId> writeItem(DriveService& drive, BrowseService&, const RequestContext& ctx, const Principal& actor,
                          const TrashNodesBatch& command, std::size_t index) {
    const auto& item = command.targets.items()[index];
    auto trashed = drive.execute(ctx, TrashNodeCommand{ item.id, item.expected }, &actor);
    if (!trashed) return trashed.error();
    return trashed.value().entry.id;
}
Result<NodeId> writeItem(DriveService&, BrowseService& browse, const RequestContext& ctx, const Principal& actor,
                         const RestoreTrashBatch& command, std::size_t index) {
    const auto& item = command.targets.items()[index];
    auto restored = browse.execute(ctx, RestoreOriginalPathCommand{ item.id, item.expected }, &actor);
    if (!restored) return restored.error();
    return restored.value().metadata.id;
}
Result<std::monostate> writeItem(DriveService& drive, BrowseService&, const RequestContext& ctx, const Principal& actor,
                                 const PurgeTrashBatch& command, std::size_t index) {
    const auto& item = command.targets.items()[index];
    auto purged = drive.execute(ctx, PurgeTrashCommand{ item.id, item.expected }, &actor);
    if (!purged) return purged.error();
    return std::monostate{};
}

enum class BatchState { Pending,
                        Running,
                        Cancelled,
                        Terminal };

/// 只允许在首项开始前赢得取消，已经执行的批次通过停止信号结束。
struct BatchControl {
    std::atomic<BatchState> state{ BatchState::Pending };
    std::uint64_t id = 0;
};
class Handle final : public TaskHandle {
public:
    explicit Handle(std::shared_ptr<BatchControl> control) : control_(std::move(control)) {}
    std::uint64_t id() const noexcept override { return control_->id; }
    CancelBeforeStartResult cancelBeforeStart() noexcept override {
        auto expected = BatchState::Pending;
        if (control_->state.compare_exchange_strong(expected, BatchState::Cancelled))
            return CancelBeforeStartResult::Cancelled;
        return expected == BatchState::Running ? CancelBeforeStartResult::AlreadyRunning : CancelBeforeStartResult::AlreadyTerminal;
    }

private:
    std::shared_ptr<BatchControl> control_;
};

/// 多次调度共用同一批的身份和有序结果，每次写入独立结束事务。
template <class Command, class Id, class Success>
class BatchWork : public std::enable_shared_from_this<BatchWork<Command, Id, Success>> {
    using Reply = BatchReply<Id, Success>;

public:
    BatchWork(MetadataExecutor& metadata, RequestContext ctx, Command cmd, BatchStopSignal shutdown,
              const DriveExecutor::BatchNow& now,
              std::shared_ptr<BatchControl> control, Completion<Reply> callback)
        : metadata_(metadata), context_(std::move(ctx)), command_(std::move(cmd)), shutdown_(std::move(shutdown)), now_(now), control_(std::move(control)), callback_(std::move(callback)), progress_(command_.targets.items().size()) {}

    TaskSubmission schedule() noexcept {
        try {
            auto self = this->shared_from_this();
            return metadata_.submitOperation([self](MetadataWorkerResources& resources) { return self->step(resources); },
                                             [self](TaskCompletion<void> done) { self->completed(std::move(done)); });
        } catch (const std::bad_alloc&) {
            return SubmitError::InternalError;
        }
    }

private:
    /// 在工作线程最多写一项，首项开始前取得后续操作要复核的身份。
    Result<void> step(MetadataWorkerResources& resources) {
        auto* store = dynamic_cast<BrowseMetadataStore*>(resources.metadata.get());
        if (!store || !resources.clock || !resources.nodeIds || !resources.driveIds) return ErrorCode::InternalError;
        if (!actor_) {
            if (control_->state.load() == BatchState::Cancelled) return {};
            auto view = store->beginRead();
            if (!view) return view.error();
            auto actor = view.value()->authorization().requireActiveSession(context_.credential, resources.clock->now());
            if (!actor) return actor.error();
            actor_ = actor.value();
        }
        const auto now = now_();
        if (shutdown_.requested()) command_.stop.requestStop();
        if (!progress_.begin(command_.targets, command_.stop, now)) return {};
        auto expected = BatchState::Pending;
        if (!control_->state.compare_exchange_strong(expected, BatchState::Running) && expected == BatchState::Cancelled)
            return {};
        DriveService drive(*store, *resources.clock, *resources.nodeIds, *resources.driveIds);
        BrowseService browse(*store, *resources.clock, *resources.nodeIds);
        // 写入抛出时保留重连标志，且只把实际启动的目标标为未知。
        writing_ = true;
        resources.needsFreshConnection = true;
        auto result = writeItem(drive, browse, context_, *actor_, command_, progress_.size());
        resources.needsFreshConnection = !result && result.error().code == ErrorCode::CommitOutcomeUnknown;
        progress_.record(command_.targets, std::move(result));
        writing_ = false;
        return {};
    }

    /// 在所属循环决定继续投递或返回已有结果，无法确认的写入不能重放。
    void completed(TaskCompletion<void> done) {
        auto* status = std::get_if<Result<void>>(&done.outcome);
        if (!actor_ && status && !*status) {
            auto code = status->error().code;
            finish(Result<Reply>{ code == ErrorCode::CommitOutcomeUnknown ? ErrorCode::InternalError : code });
            return;
        }
        if (!status && !actor_) {
            finish(CancelledBeforeStart{});
            return;
        }
        if (control_->state.load() == BatchState::Cancelled) {
            finish(CancelledBeforeStart{});
            return;
        }
        if (writing_) progress_.record(command_.targets, ErrorCode::CommitOutcomeUnknown);
        if (!status || !*status || shutdown_.requested() || command_.stop.requested())
            progress_.stop(command_.targets, BatchStop::ServiceUnavailable);
        if (progress_.size() < command_.targets.items().size()) {
            if (std::holds_alternative<AcceptedTask>(schedule())) return;
            progress_.stop(command_.targets, BatchStop::ServiceUnavailable);
        }
        finish(Result<Reply>{ progress_.take() });
    }

    template <class Outcome>
    void finish(Outcome outcome) {
        auto previous = control_->state.exchange(BatchState::Terminal);
        if (previous == BatchState::Cancelled)
            callback_({ control_->id, CancelledBeforeStart{} });
        else
            callback_({ control_->id, std::move(outcome) });
    }

    MetadataExecutor& metadata_;
    RequestContext context_;
    Command command_;
    BatchStopSignal shutdown_;
    const DriveExecutor::BatchNow& now_;
    std::shared_ptr<BatchControl> control_;
    Completion<Reply> callback_;
    BatchProgress<Id, Success> progress_;
    std::optional<Principal> actor_;
    bool writing_ = false;
};
}  // namespace

template <class C, class Id, class Success>
TaskSubmission DriveExecutor::enqueueBatch(RequestContext ctx, C cmd, Completion<BatchReply<Id, Success>> callback) {
    loop_.assertInLoopThread();
    if (stopping_) return SubmitError::Stopping;
    if (!callback) return SubmitError::InternalError;
    if (outstanding_ >= limit_) return SubmitError::QueueFull;
    try {
        auto control = std::make_shared<BatchControl>();
        auto handle = std::make_unique<Handle>(control);
        auto retire = [this, callback = std::move(callback)](TaskCompletion<BatchReply<Id, Success>> done) {
            struct Retire {
                std::size_t& count;
                ~Retire() { --count; }
            } guard{ outstanding_ };
            callback(std::move(done));
        };
        auto work = std::make_shared<BatchWork<C, Id, Success>>(metadata_, std::move(ctx), std::move(cmd),
                                                                shutdown_, batchNow_, control, std::move(retire));
        auto submitted = work->schedule();
        if (auto error = std::get_if<SubmitError>(&submitted)) return *error;
        control->id = std::get<AcceptedTask>(submitted).handle->id();
        ++outstanding_;
        return AcceptedTask{ std::move(handle) };
    } catch (const std::bad_alloc&) {
        return SubmitError::InternalError;
    }
}

TaskSubmission DriveExecutor::submit(RequestContext ctx, MoveNodesBatch cmd, Completion<BatchReply<NodeId>> cb) {
    return enqueueBatch(std::move(ctx), std::move(cmd), std::move(cb));
}
TaskSubmission DriveExecutor::submit(RequestContext ctx, TrashNodesBatch cmd, Completion<BatchReply<NodeId, TrashId>> cb) {
    return enqueueBatch(std::move(ctx), std::move(cmd), std::move(cb));
}
TaskSubmission DriveExecutor::submit(RequestContext ctx, RestoreTrashBatch cmd, Completion<BatchReply<TrashId, NodeId>> cb) {
    return enqueueBatch(std::move(ctx), std::move(cmd), std::move(cb));
}
TaskSubmission DriveExecutor::submit(RequestContext ctx, PurgeTrashBatch cmd, Completion<BatchReply<TrashId>> cb) {
    return enqueueBatch(std::move(ctx), std::move(cmd), std::move(cb));
}
}  // namespace anof::runtime
