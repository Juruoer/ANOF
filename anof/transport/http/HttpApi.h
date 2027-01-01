// 定义服务启动前的 HTTP 装配入口及各类请求的期限。

#pragma once
#include <anof/application/drive/CreateDirectory.h>
#include <anof/application/ports/AccountDeletionDispatcher.h>
#include <anof/application/ports/ActivityDispatcher.h>
#include <anof/application/ports/AdminResourceDispatcher.h>
#include <anof/application/ports/BatchDispatcher.h>
#include <anof/application/ports/BrowseDispatcher.h>
#include <anof/application/ports/CursorAuthenticator.h>
#include <anof/application/ports/DriveDispatcher.h>
#include <anof/application/ports/HistoryDeletionDispatcher.h>
#include <anof/application/ports/IdentityDispatcher.h>
#include <anof/application/ports/InstancePreparation.h>
#include <anof/application/ports/InviteHistoryDispatcher.h>
#include <anof/application/ports/OverviewDispatcher.h>
#include <anof/application/ports/ServerInfo.h>
#include <anof/application/ports/SessionManagementDispatcher.h>
#include <anof/application/ports/SessionTokenCodec.h>
#include <anof/application/ports/ShareDispatcher.h>
#include <anof/application/ports/TransferDispatcher.h>
#include <anof/application/ports/TransferPolicyDispatcher.h>
#include <anof/transport/http/RequestTrace.h>
#include <muduox/net/http/HttpServer.h>

namespace anof::http {

/// 为已解析身份的目录请求创建回调。
/// 只在调用期间借用请求，后续发送须使用原循环的 writer。
using CreateDirectoryStream = std::function<muduox::net::HttpStreamCallbacks(
    RequestContext, const muduox::net::HttpRequest&, const std::shared_ptr<muduox::net::HttpResponseWriter>&)>;

/// 限制同时处理的交换数和各阶段的绝对期限，时间单位为秒。
struct HttpApiOptions {
    std::size_t maxInFlight = 128;
    // 允许收紧期限供部署和测试使用，不允许扩大或禁用契约期限。
    double bodySeconds = 15;
    double responseSeconds = 30;
    double patchBodySeconds = 300;
    double patchResponseSeconds = 60;
    double contentResponseSeconds = 21600;
};

/// 为 HTTP 服务装配路由、请求预检和交换观测。
/// 构造时建立选择器，启动监听前用 configure 将策略交给服务器。服务的启动与停止由调用方负责。
/// 服务器持有回调副本，回调借用的端口和标识生成器须存活到 HTTP 清理和在途任务完成。
class HttpApi {
public:
    /// 校验入口配置并为各路由绑定调度器。缺少 ready、目录回调或期限设置无效时抛出 invalid_argument。
    /// 按值保存公开能力 capabilities，借用 sessions 和 activity 处理登录会话、审计及统计。
    /// stream 接收自有身份上下文，只在调用期间借用请求。回调引用的资源须覆盖所有交换及其异步工作。
    HttpApi(const SessionTokenCodec& codec, const RequestIdentity& identity, std::function<bool()> ready,
            CreateDirectoryStream stream, IdentityDispatcher& identityDispatcher,
            InviteHistoryDispatcher& inviteHistory, AccountDeletionDispatcher& accountDeletionDispatcher,
            TransferDispatcher& transferDispatcher, DriveDispatcher& driveDispatcher,
            BrowseDispatcher& browseDispatcher, ManagementBatchDispatcher& managementBatch,
            DriveBatchDispatcher& driveBatch, TransferPolicyDispatcher& policyDispatcher,
            TransferCapacityDispatcher& capacityDispatcher, AdminResourceDispatcher& resources, ShareDispatcher& shares,
            ShareActionDispatcher& actions, HistoryDeletionDispatcher& deletion, OverviewDispatcher& overview,
            const CursorAuthenticator& cursorAuthenticator, const InstanceConfiguration& configuration,
            SessionManagementDispatcher& sessions, ActivityDispatcher& activity, ServerInfo capabilities, HttpObservation observation = {}, HttpApiOptions options = {});
    HttpApi(const HttpApi&) = delete;
    HttpApi& operator=(const HttpApi&) = delete;
    /// 为服务器设置单循环处理、输入输出限制、超时、观测和请求选择器。
    /// 在服务器所属循环、启动监听前调用。一个 HttpApi 实例只能配置一次，重复调用抛出 logic_error。
    void configure(muduox::net::HttpServer& server);

private:
    IdentityDispatcher& identityDispatcher_;
    TransferDispatcher& transferDispatcher_;
    DriveDispatcher& driveDispatcher_;
    muduox::net::HttpRequestSelector selector_;
    RequestTrace trace_;
    bool configured_ = false;
};

}  // namespace anof::http
