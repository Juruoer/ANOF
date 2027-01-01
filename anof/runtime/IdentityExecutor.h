// 声明账户与邀请操作所需的执行资源、并发预算和停机通知。

#pragma once
#include <anof/application/ports/AccountDeletionDispatcher.h>
#include <anof/application/ports/BatchDispatcher.h>
#include <anof/application/ports/HistoryDeletionDispatcher.h>
#include <anof/application/ports/IdentityDispatcher.h>
#include <anof/application/ports/InviteHistoryDispatcher.h>
#include <anof/application/ports/PasswordHasher.h>
#include <anof/application/ports/SessionManagementDispatcher.h>
#include <anof/application/ports/ShareDispatcher.h>
#include <anof/runtime/MetadataExecutor.h>

namespace anof::runtime {
/// 仅由口令线程持有的计算资源，业务事务不得跨越验密等待。
struct PasswordWorkerResources {
    std::unique_ptr<PasswordHasher> hasher;
    EncodedPasswordHash dummy;
};

/// 分别限制所有身份任务和跨越口令计算的工作流数量。
struct IdentityExecutorOptions {
    std::size_t maxOutstanding = 128;
    // 包含读快照、排队、计算及最终事务，直到完成回调退出。
    std::size_t maxPasswordRequests = 8;
    SessionSettings sessions{};
};

/// 调度身份、账户和邀请操作，将耗时的口令计算从串行的元数据读写中分离。
/// 跨线程只传递自有快照。所属事件循环处理取消和最终通知，分别限制身份任务总量与需要口令计算的任务数。
class IdentityExecutor final : public IdentityDispatcher, public SessionManagementDispatcher, public AccountDeletionDispatcher, public ManagementBatchDispatcher, public InviteHistoryDispatcher, public ShareManagementDispatcher {
public:
    /// 访客兑换和只读请求独立验证账户，不能借用普通节点授权。
    TaskSubmission submit(VisitorContext, OpenShare, Completion<ShareExchange>);
    /// 预检与每个目标分开派发，共用一个身份任务名额。
    TaskSubmission submit(RequestContext, SaveSharedNodes, Completion<SaveSharedNodesReply>);
    TaskSubmission submit(VisitorContext, ShareAccess, Completion<ShareVisit>);
    TaskSubmission submit(VisitorContext, ListSharedChildren, Completion<Page<SharedNode, ChildPosition>>);

    /// 分享管理复用身份调度。只有带密码的创建操作占用口令工作流名额。
    TaskSubmission submit(RequestContext, CreateShare, Completion<ShareLink>) override;
    TaskSubmission submit(RequestContext, ListShares, Completion<Page<ShareInfo, SharePosition>>) override;
    TaskSubmission submit(RequestContext, GetShare, Completion<ShareInfo>) override;
    TaskSubmission submit(RequestContext, RevealShare, Completion<ShareLink>) override;
    TaskSubmission submit(RequestContext, RevokeShare, Completion<void>) override;
    TaskSubmission submit(RequestContext, DeleteShareHistory, Completion<void>) override;
    /// 每项重新验证本人身份并单独提交。
    TaskSubmission submit(RequestContext, ShareBatch, Completion<BatchReply<ShareId>>) override;

    /// 删除单条邀请或逐项执行管理员批次，仍使用身份执行器的在途名额。
    TaskSubmission submit(RequestContext, DeleteInviteCommand, Completion<void>);
    TaskSubmission submit(RequestContext, DeleteInvitesBatch, Completion<BatchReply<InviteId>>);

    /// 在口令线程创建资源，避免从事件循环移交正在使用的计算对象。
    using Factory = std::function<Result<PasswordWorkerResources>()>;

    /// 借用元数据执行器，身份和口令任务分别受选项中的额度约束。
    IdentityExecutor(muduox::net::EventLoop&, MetadataExecutor&, IdentityExecutorOptions = {});
    // 保持 metadata 和 loop 存活，先 requestStop 并等待 stopped，禁止在回调内析构。
    ~IdentityExecutor() override;

    /// 元数据执行器就绪后启动口令线程，结果经所属循环交付。
    Result<void> start(Factory, MetadataExecutor::Started = {}, MetadataExecutor::Stopped = {});

    /// 停止准入并排空已接纳工作，结束前保持元数据线程可用。
    void requestStop();

    /// 通知传输协调器复查停用账户，布尔值表示提交是否已确认。
    void setUserDisabledObserver(std::function<void(UserId, bool)>);

    /// 检查任务及口令线程是否已经完成退出。
    bool stopped() const;

    /// 按可选状态分页读取注销任务。
    TaskSubmission submit(RequestContext, ListDeletions, Completion<BoundDeletionPage>) override;

    /// 逐项启动账户注销，复用本批的管理员验密结果。
    TaskSubmission submit(RequestContext, DeleteUsersBatch, Completion<BatchReply<UserId, AccountDeletionStatus>>) override;

    /// 逐账户禁用，保留先前已成功项。
    TaskSubmission submit(RequestContext, DisableUsersBatch, Completion<BatchReply<UserId>>) override;

    /// 异步读取仍可回看的邀请码明文。
    TaskSubmission submit(RequestContext, RevealInviteCommand, Completion<RevealedInvite>) override;

    /// 逐项撤销邀请，保留可见的历史记录。
    TaskSubmission submit(RequestContext, RevokeInvitesBatch, Completion<BatchReply<InviteId>>) override;

    /// 异步受理本人或管理员提出的注销，清理另行推进。
    TaskSubmission submit(RequestContext, RequestAccountDeletion, Completion<AccountDeletionStatus>) override;

    /// 异步读取指定注销任务的进度与阻塞原因。
    TaskSubmission submit(RequestContext, GetAccountDeletion, Completion<AccountDeletionStatus>) override;

    /// 异步使用邀请码注册账户，密码和邀请码随请求移交。
    TaskSubmission submit(RequestId, RegisterCommand, Completion<UserProfile>) override;

    /// 异步验证登录凭据并按请求的模式签发会话。
    TaskSubmission submit(RequestId, LoginCommand, Completion<LoginResult>) override;

    /// 本人会话管理共用身份队列，不占用密码计算名额。
    TaskSubmission submit(RequestContext, ListSessionsCommand, Completion<ActiveSessionList>) override;
    TaskSubmission submit(RequestContext, RevokeSessionCommand, Completion<void>) override;
    TaskSubmission submit(RequestContext, RevokeOtherSessionsCommand, Completion<void>) override;

    /// 异步撤销本次请求使用的会话。
    TaskSubmission submit(RequestContext, LogoutCommand, Completion<void>) override;

    /// 异步读取当前会话对应的账户。
    TaskSubmission submit(RequestContext, GetMeCommand, Completion<CurrentUserView>) override;

    /// 按指定使用次数和期限签发邀请码。
    TaskSubmission submit(RequestContext, CreateInviteCommand, Completion<CreatedInvite>) override;

    /// 异步使指定邀请失效，保留历史记录。
    TaskSubmission submit(RequestContext, RevokeInviteCommand, Completion<void>) override;

    /// 异步列出当前身份可访问的空间。
    TaskSubmission submit(RequestContext, ListSpacesCommand, Completion<std::vector<SpaceView>>) override;

    /// 异步读取指定节点的元数据，不读取文件正文。
    TaskSubmission submit(RequestContext, GetNodeCommand, Completion<NodeDetails>) override;

    /// 异步修改当前账户的显示名称，保留登录名。
    TaskSubmission submit(RequestContext, UpdateDisplayNameCommand, Completion<UserProfile>) override;

    /// 异步验证原密码并替换当前账户的凭据。
    TaskSubmission submit(RequestContext, ChangePasswordCommand, Completion<void>) override;

    /// 以管理员身份读取指定账户。
    TaskSubmission submit(RequestContext, GetUserCommand, Completion<AdminUserView>) override;

    /// 按预期版本启用或禁用目标账户。
    TaskSubmission submit(RequestContext, SetUserEnabledCommand, Completion<AdminUserView>) override;

    /// 异步查询指定范围的用量、预留和限额。
    TaskSubmission submit(RequestContext, GetQuotaCommand, Completion<ManagedQuota>) override;

    /// 按预期版本修改逻辑额度上限。
    TaskSubmission submit(RequestContext, SetQuotaLimitCommand, Completion<ManagedQuota>) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}  // namespace anof::runtime
