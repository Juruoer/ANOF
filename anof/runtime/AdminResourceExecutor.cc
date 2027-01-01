#include <anof/application/identity/ActivityService.h>
#include <anof/application/identity/AdminResourceService.h>
#include <anof/runtime/AdminResourceExecutor.h>
#include <anof/runtime/UploadExecutor.h>
#include <muduox/net/EventLoop.h>

#include <type_traits>

namespace anof::runtime {
AdminResourceExecutor::AdminResourceExecutor(muduox::net::EventLoop& loop, MetadataExecutor& metadata, InstanceTransferLimits limits, UploadExecutor* transfers, AuditRetentionDays days)
    : loop_(loop), metadata_(metadata), limits_(limits), transfers_(transfers), days_(days) {
    loop_.assertInLoopThread();
}

void AdminResourceExecutor::requestStop() {
    loop_.assertInLoopThread();
    stopping_ = true;
}

template <class Command, class T>
TaskSubmission AdminResourceExecutor::enqueue(RequestContext context, Command command, Completion<T> callback) {
    loop_.assertInLoopThread();
    if (stopping_) return SubmitError::Stopping;
    if (!callback) return SubmitError::InternalError;
    constexpr bool write = std::is_same_v<Command, SetQuotaDefaults>;
    try {
        auto result = std::make_shared<Result<T>>(ErrorCode::InternalError);
        return metadata_.submitOperation(
            [context, command, limits = limits_, days = days_, result](MetadataWorkerResources& resources) -> Result<void> {
                // 写任务抛出异常时也必须在下一笔任务前重开连接，不能重放。
                if constexpr (write) resources.needsFreshConnection = true;
                if constexpr (write || std::is_same_v<Command, GetQuotaDefaults>)
                    *result = AdminResourceService(*resources.metadata, *resources.clock, limits).execute(context, command);
                else
                    *result = ActivityService(*resources.metadata, *resources.clock, days).execute(context, command);
                if constexpr (write)
                    resources.needsFreshConnection = !*result && result->error().code == ErrorCode::CommitOutcomeUnknown;
                return {};
            },
            [result, callback = std::move(callback)](TaskCompletion<void> completion) {
                if (std::holds_alternative<CancelledBeforeStart>(completion.outcome)) {
                    callback({ completion.taskId, CancelledBeforeStart{} });
                    return;
                }
                auto& status = std::get<Result<void>>(completion.outcome);
                if (!status) *result = status.error();
                callback({ completion.taskId, std::move(*result) });
            },
            write ? ErrorCode::CommitOutcomeUnknown : ErrorCode::InternalError);
    } catch (const std::bad_alloc&) {
        return SubmitError::InternalError;
    }
}

TaskSubmission AdminResourceExecutor::submit(RequestContext ctx, GetQuotaDefaults cmd, Completion<QuotaDefaultsView> cb) {
    return enqueue(ctx, cmd, std::move(cb));
}
TaskSubmission AdminResourceExecutor::submit(RequestContext ctx, SetQuotaDefaults cmd, Completion<QuotaDefaultsView> cb) {
    return enqueue(ctx, cmd, std::move(cb));
}
TaskSubmission AdminResourceExecutor::submit(RequestContext ctx, SecurityEventsCommand cmd, Completion<SecurityEventPage> cb) {
    return enqueue(ctx, cmd, std::move(cb));
}
TaskSubmission AdminResourceExecutor::submit(RequestContext ctx, AuditEventsCommand cmd, Completion<AdminAuditPage> cb) {
    return enqueue(ctx, cmd, std::move(cb));
}
TaskSubmission AdminResourceExecutor::submit(RequestContext ctx, StorageStatisticsCommand cmd, Completion<StorageComposition> cb) {
    return enqueue(ctx, cmd, std::move(cb));
}
TaskSubmission AdminResourceExecutor::overview(RequestContext ctx, Completion<AdminOverview> cb) {
    loop_.assertInLoopThread();
    if (stopping_) return SubmitError::Stopping;
    if (!transfers_ || !cb) return SubmitError::InternalError;
    return transfers_->overview(ctx, limits_, std::move(cb));
}
TaskSubmission AdminResourceExecutor::runtimeUsage(RequestContext ctx, Completion<RuntimeUsage> cb) {
    loop_.assertInLoopThread();
    if (stopping_) return SubmitError::Stopping;
    if (!transfers_ || !cb) return SubmitError::InternalError;
    try {
        return metadata_.submitOperation(
            [ctx, limits = limits_](MetadataWorkerResources& r) {
                return AdminResourceService(*r.metadata, *r.clock, limits).authorizeRuntime(ctx);
            },
            [transfers = transfers_, cb = std::move(cb)](TaskCompletion<void> done) {
                auto* result = std::get_if<Result<void>>(&done.outcome);
                if (!result) return cb({ done.taskId, CancelledBeforeStart{} });
                if (!*result) return cb({ done.taskId, Result<RuntimeUsage>{ result->error() } });
                cb({ done.taskId, transfers->usage() });
            });
    } catch (const std::bad_alloc&) {
        return SubmitError::InternalError;
    }
}
}  // namespace anof::runtime
