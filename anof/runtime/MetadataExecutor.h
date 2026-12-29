// 定义元数据线程资源、任务准入和关闭期间可观察的状态。

#pragma once
#include <anof/application/ports/AuditRetention.h>
#include <anof/application/ports/ContentStore.h>
#include <anof/application/ports/CreateDirectoryDispatcher.h>
#include <anof/application/ports/CredentialIssuer.h>
#include <anof/application/ports/DriveIdGenerator.h>
#include <anof/application/ports/IdentityIdGenerator.h>
#include <anof/application/ports/InviteProtection.h>
#include <anof/application/ports/InviteTokenCodec.h>
#include <anof/application/ports/ShareProtection.h>
#include <anof/application/ports/TransferIdGenerator.h>
#include <anof/application/ports/TransferMetadataStore.h>
#include <anof/application/sharing/VisitorService.h>

#include <cstddef>
#include <functional>
#include <memory>

namespace muduox::net {
class EventLoop;
}

namespace anof::runtime {

/// 在元数据线程内签发和查询凭据，邀请回看还需实例绑定。
struct IdentityMetadataResources {
    std::unique_ptr<IdentityIdGenerator> ids;
    std::unique_ptr<CredentialIssuer> issuer;
    std::unique_ptr<InviteTokenCodec> invites;
    std::unique_ptr<InviteProtection> protection{};
    // 仅持锁实例工厂装载，测试用的裸数据库连接不具备签发资格。
    std::unique_ptr<ShareProtection> shares{};
    SharingSettings sharing{};
    VisitSessions visits{};
};

/// 集中持有串行元数据任务共用的数据库和业务依赖。
/// 工厂在 worker 调用；所有成员也在 worker 销毁，禁止提前打开连接后跨线程搬运。
struct MetadataWorkerResources {
    std::unique_ptr<MetadataStore> metadata;
    std::unique_ptr<Clock> clock;
    std::unique_ptr<NodeIdGenerator> nodeIds;
    std::unique_ptr<IdentityMetadataResources> identity{};
    std::unique_ptr<TransferIdGenerator> transferIds{};
    // 提交结果不明时另开连接复核，取得新连接后才替换旧连接，不重放写入。
    std::function<Result<std::unique_ptr<TransferMetadataStore>>()> reopenTransfer{};
    std::unique_ptr<DriveIdGenerator> driveIds{};
    std::unique_ptr<AuditRetention> auditRetention{};
    bool needsFreshConnection = false;
    std::unique_ptr<ContentIdGenerator> contentIds{};

    /// 取得新连接后替换旧连接，失败时保留需要重开的标记。
    Result<void> reopenConnection();
};

/// 限制排队长度和事件循环每次消费的完成数。
struct MetadataExecutorOptions {
    std::size_t maxPending = 256;
    std::size_t drainBatch = 32;
};

/// 区分尚未启动、准备中、可接纳、排空和已退出。
enum class MetadataExecutorState { Created,
                                   Starting,
                                   Ready,
                                   Stopping,
                                   Stopped };

/// 未交付数包含排队、运行和等待完成通知的工作。
struct MetadataExecutorSnapshot {
    MetadataExecutorState state;
    std::size_t pending;
    std::size_t completed;
    std::size_t outstanding;
    bool running;
    std::size_t taskExceptions;
    std::size_t callbackExceptions;
    std::size_t postFailures;
};

/// 通过单一工作线程串行访问元数据，在所属事件循环交付结果。
/// 接纳时预留完成位置，回调退出前不能重用该名额。
class MetadataExecutor final : public CreateDirectoryDispatcher {
public:
    /// 在线程内建立数据库连接和附属资源。
    using Factory = std::function<Result<MetadataWorkerResources>()>;

    /// 向所属循环报告初始化结果，不能据此推断 HTTP 已经监听。
    using Started = std::function<void(Result<void>)>;

    /// 工作线程与已接纳任务均退出后交付。
    using Stopped = std::function<void()>;

    /// 创建有界队列但不打开数据库，连接由启动时提供的工厂在线程内打开。
    explicit MetadataExecutor(muduox::net::EventLoop& loop, MetadataExecutorOptions options = {});
    // 必须先 requestStop，保持 loop 运行直至 Stopped；不能在自身回调内销毁。
    // 不在析构中隐式阻塞 join，不 detach。loop 比本对象活得更久。
    ~MetadataExecutor() override;
    MetadataExecutor(const MetadataExecutor&) = delete;
    MetadataExecutor& operator=(const MetadataExecutor&) = delete;

    /// 均在所属 loop 调用。成功接纳启动后，started 延后一次；失败启动也触发 stopped。
    /// 同步拒绝（空工厂、重复启动、线程创建失败）不调用回调。
    Result<void> start(Factory factory, Started started = {}, Stopped stopped = {});

    /// 提交创建目录请求，拒绝不回调，已接纳结果在所属循环交付。
    TaskSubmission trySubmit(RequestContext context, CreateDirectoryCommand command,
                             CreateDirectoryCallback completion) override;

    /// runtime 内部阶段任务，与目录任务共用队列、完成槽和 worker；不向 HTTP 暴露任意闭包。
    using Operation = std::function<Result<void>(MetadataWorkerResources&)>;

    /// 提交一个内部阶段，调用方按能否证明未写入选择异常分类。
    TaskSubmission submitOperation(Operation, Completion<void>, ErrorCode exceptionCode = ErrorCode::CommitOutcomeUnknown);

    /// 关闭准入并尝试取消排队项，运行中的事务自行结束。
    void requestStop();

    /// 在所属循环读取队列、线程及异常统计。
    MetadataExecutorSnapshot snapshot() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace anof::runtime
