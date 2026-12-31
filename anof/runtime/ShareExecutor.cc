#include <anof/runtime/ShareExecutor.h>
namespace anof::runtime {
TaskSubmission ShareExecutor::submit(VisitorContext ctx, OpenShare cmd, Completion<ShareExchange> cb) {
    if (stopping_) return SubmitError::Stopping;
    if (!cb) return SubmitError::InternalError;
    try {
        auto id = cmd.id;
        return identity_.submit(ctx, std::move(cmd), [this, id, cb = std::move(cb)](TaskCompletion<ShareExchange> done) {
            auto* value = std::get_if<Result<ShareExchange>>(&done.outcome);
            if (value && *value && std::holds_alternative<ShareGrant>(value->value())) observe(id, ShareObservation::Visit);
            cb(std::move(done));
        });
    } catch (const std::bad_alloc&) {
        return SubmitError::InternalError;
    }
}

void ShareExecutor::observe(ShareId id, ShareObservation kind) noexcept {
    try {
        // 只在元数据队列空闲时提交。丢弃迟到通知，不排重试计时器或占用清理槽。
        if (stopping_ || observing_ || metadata_.snapshot().pending) return;
        auto task = metadata_.submitOperation([id, kind](MetadataWorkerResources& r) -> Result<void> {
            r.needsFreshConnection=true;
            auto result=observeShare(*r.metadata,id,kind);
            r.needsFreshConnection=!result&&result.error().code==ErrorCode::CommitOutcomeUnknown;
            return result; }, [this](TaskCompletion<void>) { observing_ = false; });
        observing_ = std::holds_alternative<AcceptedTask>(task);
    } catch (...) {
        // 参考计数不影响正在交付的授权或下载。
    }
}
}  // namespace anof::runtime
