#include <anof/application/browse/BrowseService.h>
#include <anof/runtime/BrowseExecutor.h>
#include <muduox/net/EventLoop.h>

#include <stdexcept>
#include <type_traits>
namespace anof::runtime {
BrowseExecutor::BrowseExecutor(muduox::net::EventLoop& loop, MetadataExecutor& metadata, std::size_t limit)
    : loop_(loop), metadata_(metadata), limit_(limit) {
    loop_.assertInLoopThread();
    if (!limit || limit > 128) throw std::invalid_argument("Invalid browse capacity");
}
BrowseExecutor::~BrowseExecutor() {
    loop_.assertInLoopThread();
    if (outstanding_) std::terminate();
}
void BrowseExecutor::requestStop() {
    loop_.assertInLoopThread();
    stopping_ = true;
}
bool BrowseExecutor::stopped() const {
    loop_.assertInLoopThread();
    return stopping_ && !outstanding_;
}
std::size_t BrowseExecutor::outstanding() const {
    loop_.assertInLoopThread();
    return outstanding_;
}
template <class C, class T>
TaskSubmission BrowseExecutor::enqueue(RequestContext context, C command, Completion<T> callback) {
    loop_.assertInLoopThread();
    if (stopping_) return SubmitError::Stopping;
    if (!callback) return SubmitError::InternalError;
    if (outstanding_ >= limit_) return SubmitError::QueueFull;
    constexpr bool read = !std::is_same_v<C, DeleteUploadHistoryCommand> && !std::is_same_v<C, RestoreOriginalPathCommand>;
    try {
        auto result = std::make_shared<Result<T>>(ErrorCode::InternalError);
        auto submitted = metadata_.submitOperation(
            [context = std::move(context), command = std::move(command), result](MetadataWorkerResources& resources) -> Result<void> {
                auto* store = dynamic_cast<BrowseMetadataStore*>(resources.metadata.get());
                if (!store || !resources.clock || !resources.nodeIds) return ErrorCode::InternalError;
                BrowseService service(*store, *resources.clock, *resources.nodeIds);
                if constexpr (!read) resources.needsFreshConnection = true;
                *result = service.execute(context, command);
                if constexpr (!read)
                    resources.needsFreshConnection = !*result && result->error().code == ErrorCode::CommitOutcomeUnknown;
                return {};
            },
            [this, result, callback = std::move(callback)](TaskCompletion<void> completion) mutable {
                // 包含回调执行期；异常也必须归还名额。metadata负责恰一次完成与异常隔离。

                /// 把在途计数的归还绑到作用域退出，回调抛出时也要归还。
                struct Retire {
                    std::size_t& count;
                    ~Retire() { --count; }
                } retire{ outstanding_ };
                if (std::holds_alternative<CancelledBeforeStart>(completion.outcome))
                    callback({ completion.taskId, CancelledBeforeStart{} });
                else {
                    auto& status = std::get<Result<void>>(completion.outcome);
                    if (!status) *result = status.error();
                    callback({ completion.taskId, std::move(*result) });
                }
            },
            read ? ErrorCode::InternalError : ErrorCode::CommitOutcomeUnknown);
        if (std::holds_alternative<AcceptedTask>(submitted)) ++outstanding_;
        return submitted;
    } catch (const std::bad_alloc&) {
        return SubmitError::InternalError;
    }
}
TaskSubmission BrowseExecutor::submit(RequestContext c, BrowseChildrenCommand cmd, Completion<BrowseNodePage> cb) { return enqueue(std::move(c), std::move(cmd), std::move(cb)); }
TaskSubmission BrowseExecutor::submit(RequestContext c, BrowseSearchCommand cmd, Completion<BrowseNodePage> cb) { return enqueue(std::move(c), std::move(cmd), std::move(cb)); }
TaskSubmission BrowseExecutor::submit(RequestContext c, BrowseTrashCommand cmd, Completion<BrowseTrashPage> cb) { return enqueue(std::move(c), std::move(cmd), std::move(cb)); }
TaskSubmission BrowseExecutor::submit(RequestContext c, BrowseUsersCommand cmd, Completion<BrowseUserPage> cb) { return enqueue(std::move(c), std::move(cmd), std::move(cb)); }
TaskSubmission BrowseExecutor::submit(RequestContext c, BrowseInvitesCommand cmd, Completion<InviteListingPage> cb) { return enqueue(std::move(c), std::move(cmd), std::move(cb)); }
TaskSubmission BrowseExecutor::submit(RequestContext c, BrowseUploadsCommand cmd, Completion<BrowseUploadPage> cb) { return enqueue(std::move(c), std::move(cmd), std::move(cb)); }
TaskSubmission BrowseExecutor::submit(RequestContext c, GetUploadHistoryCommand cmd, Completion<UploadHistoryView> cb) { return enqueue(std::move(c), std::move(cmd), std::move(cb)); }
TaskSubmission BrowseExecutor::submit(RequestContext c, FindUploadHistoryCommand cmd, Completion<UploadHistoryView> cb) { return enqueue(std::move(c), std::move(cmd), std::move(cb)); }
TaskSubmission BrowseExecutor::submit(RequestContext c, GetHistoricalTrashCommand cmd, Completion<HistoricalTrashView> cb) { return enqueue(std::move(c), std::move(cmd), std::move(cb)); }
TaskSubmission BrowseExecutor::submit(RequestContext c, DeleteUploadHistoryCommand cmd, Completion<void> cb) {
    return enqueue(std::move(c), cmd, std::move(cb));
}
TaskSubmission BrowseExecutor::submit(RequestContext c, RestoreOriginalPathCommand cmd, Completion<NodeDetails> cb) { return enqueue(std::move(c), std::move(cmd), std::move(cb)); }
}  // namespace anof::runtime
