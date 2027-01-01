// 定义持有实例锁的服务对象、就绪条件与各类请求入口。

#pragma once

#include <anof/application/maintenance/PrepareInstance.h>
#include <anof/application/ports/CursorAuthenticator.h>
#include <anof/application/ports/ServerInfo.h>
#include <anof/runtime/AdminResourceExecutor.h>
#include <anof/runtime/AnofRuntime.h>
#include <anof/runtime/AuditRetentionExecutor.h>
#include <anof/runtime/BrowseExecutor.h>
#include <anof/runtime/DriveExecutor.h>
#include <anof/runtime/HistoryDeletionExecutor.h>
#include <anof/runtime/IdentityExecutor.h>
#include <anof/runtime/MaintenanceExecutor.h>
#include <anof/runtime/ShareExecutor.h>
#include <anof/runtime/UploadExecutor.h>
#include <anof/transport/http/CreateDirectoryHandler.h>

#include <memory>
#include <optional>

namespace anof::runtime {

/// 在事件循环使用的请求标识与令牌适配器，寿命覆盖 HTTP 接口。
struct InstanceCrypto {
    std::unique_ptr<SessionTokenCodec> tokens;
    std::unique_ptr<RequestIdentity> requests;
};

/// 组织单个实例从启动恢复、开放 HTTP 监听到停机排空的全过程，入口均由所属事件循环调用。
/// 构造时接管已准备的实例，工作线程就绪且恢复完成后才监听。停机通知发出时仍持有实例锁，析构时才释放。
class InstanceServer {
public:
    /// 接管已准备的实例及工作线程工厂，外部事件循环必须活到服务析构之后。
    InstanceServer(muduox::net::EventLoop& loop, PreparedInstance prepared, InstanceCrypto crypto,
                   MetadataExecutor::Factory worker, IdentityExecutor::Factory passwordWorker, http::HttpObservation httpObservation = {},
                   http::DirectoryTaskObserver taskObservation = {});
    // 已启动时须先到 Stopped，并在自身回调外析构；lease 最后释放。
    ~InstanceServer();
    InstanceServer(const InstanceServer&) = delete;
    InstanceServer& operator=(const InstanceServer&) = delete;

    /// 启动工作线程，完成恢复后开放监听。
    /// 接纳后 ready 恰好一次；启动中取消以 Retryable 通知，不能重启同一对象。
    /// 监听失败经 ready 返回分类；仍须等 stopped 并在回调外析构，才能释放实例锁。
    Result<void> start(MetadataExecutor::Started ready = {}, MetadataExecutor::Stopped stopped = {});

    /// 关闭新请求准入，等待 HTTP 宽限期和各执行器的清理回调。
    void requestStop();

    /// 汇总各组件进度，内部调度停止时仍可能在等待 HTTP 清理。
    RuntimeState state() const;

    /// 只在实例可对外接收请求时返回真。
    bool ready() const;

    /// 读取监听成功后取得的实际端口，不能仅凭端口判断当前就绪状态。
    std::optional<std::uint16_t> port() const;

    /// 读取实例共享的元数据任务计数。
    MetadataExecutorSnapshot metadataSnapshot() const;

    /// 检查审计清理是否因错误停止自动推进。
    bool auditRetentionPaused() const;

    /// 返回通知回调抛出异常的计数。
    std::size_t notificationExceptions() const;

    // 以下调度器和游标认证器均由服务持有，借用者不得跨实例保存引用。
    /// 借用处理注册、登录、会话和账户管理请求的调度器。
    IdentityDispatcher& identityDispatcher();
    /// 会话管理与登录共用执行器，签发和撤销由同一元数据队列串行处理。
    SessionManagementDispatcher& sessionManagementDispatcher() { return identity_; }
    /// 本构建固定装配分享、保存、预览和会话服务，Cookie 登录还依赖实例开启同源访问。
    ServerInfo serverInfo() const {
        ServerInfo info;
        info.sharing = info.shareSave = true;
        info.preview = info.previewUtf16 = info.previewQuickTime = true;
        info.sessionManagement = true;
        info.securityEvents = info.adminAuditEvents = info.storageStatistics = true;
        info.cookieLogin = prepared_.configuration.webEnabled;
        return info;
    }
    /// 分享管理与身份操作共用密码预算，管理员也只能管理本人的分享。
    /// 以带来源的兑换结果和独立的保存命令访问同一个有界分享执行器。
    ShareActionDispatcher& shareActionDispatcher() { return shares_; }
    ShareDispatcher& shareDispatcher() { return shares_; }
    /// 为管理首页提供完整概况和独立的轻量刷新。
    OverviewDispatcher& overviewDispatcher() { return adminResources_; }
    /// 个人记录和管理查询共享有界元数据队列。
    ActivityDispatcher& activityDispatcher() { return adminResources_; }
    /// 历史删除依赖身份和浏览执行器，邀请回看和撤销保留各自的入口。
    HistoryDeletionDispatcher& historyDeletionDispatcher() { return historyDeletion_; }
    InviteHistoryDispatcher& inviteHistoryDispatcher();
    ManagementBatchDispatcher& managementBatchDispatcher();
    AccountDeletionDispatcher& accountDeletionDispatcher();
    TransferDispatcher& transferDispatcher();
    AdminResourceDispatcher& adminResourceDispatcher() { return adminResources_; }
    TransferCapacityDispatcher& transferCapacityDispatcher() { return uploads_; }
    TransferPolicyDispatcher& transferPolicyDispatcher() { return uploads_; }
    DriveBatchDispatcher& driveBatchDispatcher();
    DriveDispatcher& driveDispatcher();
    BrowseDispatcher& browseDispatcher();
    const CursorAuthenticator& cursorAuthenticator() const;

private:
    /// 元数据线程准备好后启动口令线程，启动期间取消则转入清理。
    void initialized(Result<void> result);

    /// 口令线程准备好后再创建磁盘工作线程。
    void identityInitialized(Result<void> result);

    /// 先恢复未完上传，再恢复正在删除的对象，全部通过后才允许监听。
    void transferInitialized(Result<void>);

    /// 在所属循环装配 HTTP 入口并尝试监听，失败也要走停止流程。
    void listen();

    /// 所有可能提交后续事务的执行器退出后关闭元数据线程。
    void stopMetadata();

    /// 等传输和维护都不再需要文件操作时停止磁盘线程。
    void stopDisk();

    /// 移走启动回调再调用，防止重入导致重复通知。
    void notifyReady(Result<void> result);

    /// 汇合 HTTP、执行器和线程退出信号，实例锁仍由对象持有。
    void finishIfStopped();
    muduox::net::EventLoop& loop_;
    PreparedInstance prepared_;
    InstanceCrypto crypto_;
    std::unique_ptr<CursorAuthenticator> cursors_;
    MetadataExecutor::Factory worker_;
    IdentityExecutor::Factory passwordWorker_;
    http::HttpObservation httpObservation_;
    http::DirectoryTaskObserver taskObservation_;
    AnofRuntime runtime_;
    IdentityExecutor identity_;
    DriveExecutor drive_;
    BrowseExecutor browse_;
    HistoryDeletionExecutor historyDeletion_;
    DiskExecutor disk_;
    UploadExecutor uploads_;
    ShareExecutor shares_;
    AdminResourceExecutor adminResources_;
    MaintenanceExecutor maintenance_;
    AuditRetentionExecutor auditRetention_;
    std::unique_ptr<http::HttpApi> api_;
    std::unique_ptr<muduox::net::HttpServer> server_;
    MetadataExecutor::Started onReady_;
    MetadataExecutor::Stopped onStopped_;
    std::optional<std::uint16_t> port_;
    bool startCalled_ = false;
    bool stopCalled_ = false;
    bool httpStarted_ = false;
    bool httpStopped_ = true;
    bool completed_ = false;
    std::size_t notificationExceptions_ = 0;
};

/// 生产组合：工厂在 loop 初始化 crypto，在 worker 打开 SQLite 并构造 Clock/NodeIdGenerator。
/// 调用方须提供已取得的实例锁、已加载的配置和匹配的内容保护资源。
Result<std::unique_ptr<InstanceServer>> makeInstanceServer(muduox::net::EventLoop& loop, PreparedInstance prepared,
                                                           http::HttpObservation httpObservation = {}, http::DirectoryTaskObserver taskObservation = {});

}  // namespace anof::runtime
