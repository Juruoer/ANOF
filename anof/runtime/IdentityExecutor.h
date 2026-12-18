#pragma once
#include <anof/application/ports/IdentityDispatcher.h>
#include <anof/application/ports/InviteHistoryDispatcher.h>
#include <anof/application/ports/AccountDeletionDispatcher.h>
#include <anof/application/ports/BatchDispatcher.h>
#include <anof/application/ports/PasswordHasher.h>
#include <anof/runtime/MetadataExecutor.h>

namespace anof::runtime {
struct PasswordWorkerResources {
    std::unique_ptr<PasswordHasher> hasher;
    EncodedPasswordHash dummy;
};
struct IdentityExecutorOptions {
    std::size_t maxOutstanding = 128;
    // 包含读快照、排队、计算及最终事务，直到完成回调退出。
    std::size_t maxPasswordRequests = 8;
};
class IdentityExecutor final : public IdentityDispatcher, public AccountDeletionDispatcher, public ManagementBatchDispatcher, public InviteHistoryDispatcher {
public:
    using Factory = std::function<Result<PasswordWorkerResources>()>;
    IdentityExecutor(muduox::net::EventLoop&, MetadataExecutor&, IdentityExecutorOptions = {});
    // 保持 metadata 和 loop 存活，先 requestStop 并等待 stopped，禁止在回调内析构。
    ~IdentityExecutor() override;
    Result<void> start(Factory, MetadataExecutor::Started = {}, MetadataExecutor::Stopped = {});
    void requestStop();
    void setUserDisabledObserver(std::function<void(UserId, bool)>);
    bool stopped() const;
    TaskSubmission submit(RequestContext, ListDeletions, Completion<BoundDeletionPage>) override;
    TaskSubmission submit(RequestContext, DeleteUsersBatch, Completion<BatchReply<UserId, AccountDeletionStatus>>) override;
    TaskSubmission submit(RequestContext, DisableUsersBatch, Completion<BatchReply<UserId>>) override;
    TaskSubmission submit(RequestContext, RevealInviteCommand, Completion<RevealedInvite>) override;
    TaskSubmission submit(RequestContext, HideInviteCommand, Completion<InviteVisibility>) override;
    TaskSubmission submit(RequestContext, HideInvitesBatch, Completion<BatchReply<InviteId>>) override;
    TaskSubmission submit(RequestContext, RevokeInvitesBatch, Completion<BatchReply<InviteId>>) override;
    TaskSubmission submit(RequestContext, RequestAccountDeletion, Completion<AccountDeletionStatus>) override;
    TaskSubmission submit(RequestContext, GetAccountDeletion, Completion<AccountDeletionStatus>) override;
    TaskSubmission submit(RequestId, RegisterCommand, Completion<UserProfile>) override;
    TaskSubmission submit(RequestId, LoginCommand, Completion<LoginResult>) override;
    TaskSubmission submit(RequestContext, LogoutCommand, Completion<void>) override;
    TaskSubmission submit(RequestContext, GetMeCommand, Completion<CurrentUserView>) override;
    TaskSubmission submit(RequestContext, CreateInviteCommand, Completion<CreatedInvite>) override;
    TaskSubmission submit(RequestContext, RevokeInviteCommand, Completion<void>) override;
    TaskSubmission submit(RequestContext, ListSpacesCommand, Completion<std::vector<SpaceView>>) override;
    TaskSubmission submit(RequestContext, GetNodeCommand, Completion<NodeDetails>) override;
    TaskSubmission submit(RequestContext, UpdateDisplayNameCommand, Completion<UserProfile>) override;
    TaskSubmission submit(RequestContext, ChangePasswordCommand, Completion<void>) override;
    TaskSubmission submit(RequestContext, GetUserCommand, Completion<AdminUserView>) override;
    TaskSubmission submit(RequestContext, SetUserEnabledCommand, Completion<AdminUserView>) override;
    TaskSubmission submit(RequestContext, GetQuotaCommand, Completion<ManagedQuota>) override;
    TaskSubmission submit(RequestContext, SetQuotaLimitCommand, Completion<ManagedQuota>) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}  // namespace anof::runtime
