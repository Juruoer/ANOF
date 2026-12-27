// 用事件循环控制身份任务的排队、密码阶段、事务和最终交付。

#pragma once
#include <anof/application/ports/AccountDeletionDispatcher.h>
#include <anof/application/ports/BrowseDispatcher.h>
#include <anof/application/ports/IdentityDispatcher.h>
#include <muduox/net/EventLoop.h>

#include <boost/test/unit_test.hpp>
#include <optional>

namespace anof::http::testing {
/// 模拟身份、账户注销和浏览调度，保存已接纳命令供测试控制取消和完成的次序。
/// 用例在同一测试循环推进密码和最终事务阶段，再用 release 排队交付结果。
/// 夹具须存活至完成通知返回，模拟过程不启动工作线程或访问数据库。
class IdentityDispatcherFixture final : public BrowseDispatcher, public IdentityDispatcher, public AccountDeletionDispatcher {
public:
    TaskSubmission submit(RequestContext ctx, RequestAccountDeletion cmd,
                          Completion<AccountDeletionStatus> cb) override {
        return accept<RequestAccountDeletion, AccountDeletionStatus>(ctx, std::move(cmd), std::move(cb));
    }
    TaskSubmission submit(RequestContext ctx, GetAccountDeletion cmd, Completion<AccountDeletionStatus> cb) override {
        return accept<GetAccountDeletion, AccountDeletionStatus>(ctx, std::move(cmd), std::move(cb));
    }
    TaskSubmission submit(RequestContext ctx, BrowseChildrenCommand cmd, Completion<BrowseNodePage> cb) override {
        return accept<BrowseChildrenCommand, BrowseNodePage>(ctx, std::move(cmd), std::move(cb));
    }
    TaskSubmission submit(RequestContext ctx, BrowseSearchCommand cmd, Completion<BrowseNodePage> cb) override {
        return accept<BrowseSearchCommand, BrowseNodePage>(ctx, std::move(cmd), std::move(cb));
    }
    TaskSubmission submit(RequestContext ctx, BrowseTrashCommand cmd, Completion<BrowseTrashPage> cb) override {
        return accept<BrowseTrashCommand, BrowseTrashPage>(ctx, std::move(cmd), std::move(cb));
    }
    TaskSubmission submit(RequestContext ctx, BrowseUsersCommand cmd, Completion<BrowseUserPage> cb) override {
        return accept<BrowseUsersCommand, BrowseUserPage>(ctx, std::move(cmd), std::move(cb));
    }
    TaskSubmission submit(RequestContext ctx, BrowseInvitesCommand cmd, Completion<InviteListingPage> cb) override {
        return accept<BrowseInvitesCommand, InviteListingPage>(ctx, std::move(cmd), std::move(cb));
    }
    TaskSubmission submit(RequestContext ctx, BrowseUploadsCommand cmd, Completion<BrowseUploadPage> cb) override {
        return accept<BrowseUploadsCommand, BrowseUploadPage>(ctx, std::move(cmd), std::move(cb));
    }
    TaskSubmission submit(RequestContext ctx, GetUploadHistoryCommand cmd, Completion<UploadHistoryView> cb) override {
        return accept<GetUploadHistoryCommand, UploadHistoryView>(ctx, std::move(cmd), std::move(cb));
    }
    TaskSubmission submit(RequestContext ctx, FindUploadHistoryCommand cmd, Completion<UploadHistoryView> cb) override {
        return accept<FindUploadHistoryCommand, UploadHistoryView>(ctx, std::move(cmd), std::move(cb));
    }
    TaskSubmission submit(RequestContext ctx, GetHistoricalTrashCommand cmd,
                          Completion<HistoricalTrashView> cb) override {
        return accept<GetHistoricalTrashCommand, HistoricalTrashView>(ctx, std::move(cmd), std::move(cb));
    }
    TaskSubmission submit(RequestContext ctx, HideUploadHistoryCommand cmd,
                          Completion<UploadHistoryVisibility> cb) override {
        return accept<HideUploadHistoryCommand, UploadHistoryVisibility>(ctx, std::move(cmd), std::move(cb));
    }
    TaskSubmission submit(RequestContext ctx, RestoreOriginalPathCommand cmd, Completion<NodeDetails> cb) override {
        return accept<RestoreOriginalPathCommand, NodeDetails>(ctx, std::move(cmd), std::move(cb));
    }

    /// 区分尚能取消、已经进入最终事务和已排队等待通知的任务。
    enum class Phase { Queued,
                       Password,
                       FinalTransaction,
                       Ready,
                       Delivered };
    /// 跨命令类型保留任务阶段和取消标志。
    struct Job {
        std::uint64_t id;
        Phase phase = Phase::Queued;
        bool cancelled = false;
        virtual ~Job() = default;
        virtual void deliver() = 0;
    };
    /// 在通知前释放命令，防止测试依赖交付后仍残留的密码。
    template <typename Command, typename Value, typename Context = RequestContext>
    struct TypedJob final : Job {
        Context context;
        std::optional<Command> command;
        Completion<Value> completion;
        std::optional<Result<Value>> result;
        TypedJob(Context ctx, Command cmd, Completion<Value> callback)
            : context(ctx), command(std::move(cmd)), completion(std::move(callback)) {}
        void deliver() override {
            command.reset();  // 模拟 worker 已结束，任务命令不遗留密码。
            auto callback = std::move(completion);
            if (this->cancelled)
                callback({ this->id, CancelledBeforeStart{} });
            else
                callback({ this->id, result ? std::move(*result) : Result<Value>(ErrorCode::InternalError) });
            result.reset();
        }
    };
    explicit IdentityDispatcherFixture(muduox::net::EventLoop& loop) : loop_(loop) {}
    std::optional<SubmitError> rejection;
    bool throwOnSubmit = false;
    std::size_t capacity = 128;
    std::size_t submissions = 0;
    std::size_t deliveries = 0;
    std::size_t cancellations = 0;
    std::vector<std::shared_ptr<Job>> jobs;
    /// 将未取消的排队任务推进到可中断的密码阶段。
    bool startPassword(const std::shared_ptr<Job>& job) {
        loop_.assertInLoopThread();
        if (job->cancelled || job->phase != Phase::Queued) return false;
        job->phase = Phase::Password;
        return true;
    }
    /// 模拟越过取消界限，之后即使交换终止也须返回事务结果。
    bool startFinal(const std::shared_ptr<Job>& job) {
        loop_.assertInLoopThread();
        if (job->cancelled || (job->phase != Phase::Queued && job->phase != Phase::Password)) return false;
        job->phase = Phase::FinalTransaction;
        return true;
    }
    /// 将指定任务的完成通知排入测试循环。重复调用不重复交付，回调返回后才归还容量。
    void release(const std::shared_ptr<Job>& job) {
        loop_.assertInLoopThread();
        if (job->phase == Phase::Ready || job->phase == Phase::Delivered) return;
        job->phase = Phase::Ready;
        loop_.queueInLoop([this, job] {
            job->phase = Phase::Delivered;
            job->deliver();
            ++deliveries;  // 完成回调归还后才释放名额。
        });
    }
    /// 为夹具退出时仍待完成的任务安排通知。
    void releaseAll() {
        for (const auto& job : jobs) release(job);
    }
    TaskSubmission submit(RequestId context, RegisterCommand command, Completion<UserProfile> completion) override {
        return accept<RegisterCommand, UserProfile>(context, std::move(command), std::move(completion));
    }
    TaskSubmission submit(RequestId context, LoginCommand command, Completion<LoginResult> completion) override {
        return accept<LoginCommand, LoginResult>(context, std::move(command), std::move(completion));
    }
    TaskSubmission submit(RequestContext context, LogoutCommand command, Completion<void> completion) override {
        return accept<LogoutCommand, void>(context, std::move(command), std::move(completion));
    }
    TaskSubmission submit(RequestContext context, GetMeCommand command, Completion<CurrentUserView> completion) override {
        return accept<GetMeCommand, CurrentUserView>(context, std::move(command), std::move(completion));
    }
    TaskSubmission submit(RequestContext context, CreateInviteCommand command, Completion<CreatedInvite> completion) override {
        return accept<CreateInviteCommand, CreatedInvite>(context, std::move(command), std::move(completion));
    }
    TaskSubmission submit(RequestContext context, RevokeInviteCommand command, Completion<void> completion) override {
        return accept<RevokeInviteCommand, void>(context, std::move(command), std::move(completion));
    }
    TaskSubmission submit(RequestContext context, ListSpacesCommand command, Completion<std::vector<SpaceView>> completion) override {
        return accept<ListSpacesCommand, std::vector<SpaceView>>(context, std::move(command), std::move(completion));
    }
    TaskSubmission submit(RequestContext context, GetNodeCommand command, Completion<NodeDetails> completion) override {
        return accept<GetNodeCommand, NodeDetails>(context, std::move(command), std::move(completion));
    }
    TaskSubmission submit(RequestContext context, UpdateDisplayNameCommand command, Completion<UserProfile> completion) override {
        return accept<UpdateDisplayNameCommand, UserProfile>(context, std::move(command), std::move(completion));
    }
    TaskSubmission submit(RequestContext context, ChangePasswordCommand command, Completion<void> completion) override {
        return accept<ChangePasswordCommand, void>(context, std::move(command), std::move(completion));
    }
    TaskSubmission submit(RequestContext context, GetUserCommand command, Completion<AdminUserView> completion) override {
        return accept<GetUserCommand, AdminUserView>(context, std::move(command), std::move(completion));
    }
    TaskSubmission submit(RequestContext context, SetUserEnabledCommand command, Completion<AdminUserView> completion) override {
        return accept<SetUserEnabledCommand, AdminUserView>(context, std::move(command), std::move(completion));
    }
    TaskSubmission submit(RequestContext context, GetQuotaCommand command, Completion<ManagedQuota> completion) override {
        return accept<GetQuotaCommand, ManagedQuota>(context, std::move(command), std::move(completion));
    }
    TaskSubmission submit(RequestContext context, SetQuotaLimitCommand command, Completion<ManagedQuota> completion) override {
        return accept<SetQuotaLimitCommand, ManagedQuota>(context, std::move(command), std::move(completion));
    }

private:
    /// 根据当前阶段模拟取消与开始工作的竞争。
    struct Handle final : TaskHandle {
        IdentityDispatcherFixture& owner;
        std::shared_ptr<Job> job;
        Handle(IdentityDispatcherFixture& value, std::shared_ptr<Job> task) : owner(value), job(std::move(task)) {}
        CancelBeforeStartResult cancelBeforeStart() noexcept override {
            owner.loop_.assertInLoopThread();
            ++owner.cancellations;
            if (job->phase == Phase::FinalTransaction) return CancelBeforeStartResult::AlreadyRunning;
            if (job->phase == Phase::Ready || job->phase == Phase::Delivered || job->cancelled)
                return CancelBeforeStartResult::AlreadyTerminal;
            job->cancelled = true;
            return CancelBeforeStartResult::Cancelled;
        }
        std::uint64_t id() const noexcept override { return job->id; }
    };

public:
    /// 投递拒绝时不登记任务，接纳后由用例手动释放完成通知。
    template <typename Command, typename Value, typename Context>
    TaskSubmission accept(Context context, Command command, Completion<Value> completion) {
        loop_.assertInLoopThread();
        ++submissions;
        if (throwOnSubmit) throw std::runtime_error("Injected pre-admission failure");
        if (rejection) return *rejection;
        if (jobs.size() - deliveries >= capacity) return SubmitError::QueueFull;
        auto job = std::make_shared<TypedJob<Command, Value, Context>>(context, std::move(command), std::move(completion));
        job->id = jobs.size() + 1;
        jobs.push_back(job);
        return AcceptedTask{ std::make_unique<Handle>(*this, job) };
    }

private:
    muduox::net::EventLoop& loop_;
};
}  // namespace anof::http::testing
