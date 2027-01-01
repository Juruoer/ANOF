// 为回环 HTTP 测试提供独立客户端、可控字节额度和误投检测。

#pragma once
#include <anof/application/ports/AccountDeletionDispatcher.h>
#include <anof/transport/http/BrowseProtocol.h>
#include <anof/transport/http/HttpApi.h>
#include <sys/socket.h>
#include <tests/support/ActivityFixture.h>
#include <tests/support/AdminResourceDispatcherFixture.h>
#include <tests/support/SessionManagementFixture.h>
#include <tests/support/ShareDispatcherFixture.h>
#include <tests/support/TransferCapacityDispatcherFixture.h>
#include <unistd.h>

#include <boost/test/unit_test.hpp>
#include <cerrno>
#include <cstdio>
#include <map>
#include <stdexcept>

namespace anof::http::testing {
using namespace muduox::net;
inline InstanceConfiguration developmentConfiguration() {
    InstanceConfiguration value;
    value.developmentHttp = true;
    return value;
}
/// 用连接和交换序号生成可复算的测试请求标识。
class Identity final : public RequestIdentity {
public:
    RequestId forExchange(std::uint64_t connection, std::uint64_t request) const override {
        char value[37];
        std::snprintf(value, sizeof value, "%08x-0000-4000-8000-%012llx", static_cast<unsigned>(connection),
                      static_cast<unsigned long long>(request));
        return RequestId::parse(value).value();
    }
};
/// 用固定凭据隔离 HTTP 提取逻辑与真实会话算法。
class Codec final : public SessionTokenCodec {
public:
    mutable int calls = 0;
    Result<SessionDigest> digestBearer(std::string_view token) const override {
        ++calls;
        if (token != "test-token") return ErrorCode::Unauthenticated;
        return SessionDigest(SessionDigest::Bytes{});
    }
};
/// 其他业务测试一旦进入任一身份重载就报告路由错误。
class UnexpectedIdentityDispatcher final : public IdentityDispatcher, public AccountDeletionDispatcher {
public:
    TaskSubmission submit(RequestContext, RequestAccountDeletion, Completion<AccountDeletionStatus>) override {
        BOOST_ERROR("Unexpected deletion submission");
        return SubmitError::InternalError;
    }
    TaskSubmission submit(RequestContext, GetAccountDeletion, Completion<AccountDeletionStatus>) override {
        BOOST_ERROR("Unexpected deletion submission");
        return SubmitError::InternalError;
    }
    TaskSubmission submit(RequestId, RegisterCommand, Completion<UserProfile>) override {
        BOOST_ERROR("Unexpected identity submission: RegisterCommand");
        return SubmitError::InternalError;
    }
    TaskSubmission submit(RequestId, LoginCommand, Completion<LoginResult>) override {
        BOOST_ERROR("Unexpected identity submission: LoginCommand");
        return SubmitError::InternalError;
    }
    TaskSubmission submit(RequestContext, LogoutCommand, Completion<void>) override {
        BOOST_ERROR("Unexpected identity submission: LogoutCommand");
        return SubmitError::InternalError;
    }
    TaskSubmission submit(RequestContext, GetMeCommand, Completion<CurrentUserView>) override {
        BOOST_ERROR("Unexpected identity submission: GetMeCommand");
        return SubmitError::InternalError;
    }
    TaskSubmission submit(RequestContext, CreateInviteCommand, Completion<CreatedInvite>) override {
        BOOST_ERROR("Unexpected identity submission: CreateInviteCommand");
        return SubmitError::InternalError;
    }
    TaskSubmission submit(RequestContext, RevokeInviteCommand, Completion<void>) override {
        BOOST_ERROR("Unexpected identity submission: RevokeInviteCommand");
        return SubmitError::InternalError;
    }
    TaskSubmission submit(RequestContext, ListSpacesCommand, Completion<std::vector<SpaceView>>) override {
        BOOST_ERROR("Unexpected identity submission: ListSpacesCommand");
        return SubmitError::InternalError;
    }
    TaskSubmission submit(RequestContext, GetNodeCommand, Completion<NodeDetails>) override {
        BOOST_ERROR("Unexpected identity submission: GetNodeCommand");
        return SubmitError::InternalError;
    }
    TaskSubmission submit(RequestContext, UpdateDisplayNameCommand, Completion<UserProfile>) override {
        BOOST_ERROR("Unexpected identity submission: UpdateDisplayNameCommand");
        return SubmitError::InternalError;
    }
    TaskSubmission submit(RequestContext, ChangePasswordCommand, Completion<void>) override {
        BOOST_ERROR("Unexpected identity submission: ChangePasswordCommand");
        return SubmitError::InternalError;
    }
    TaskSubmission submit(RequestContext, GetUserCommand, Completion<AdminUserView>) override {
        BOOST_ERROR("Unexpected identity submission: GetUserCommand");
        return SubmitError::InternalError;
    }
    TaskSubmission submit(RequestContext, SetUserEnabledCommand, Completion<AdminUserView>) override {
        BOOST_ERROR("Unexpected identity submission: SetUserEnabledCommand");
        return SubmitError::InternalError;
    }
    TaskSubmission submit(RequestContext, GetQuotaCommand, Completion<ManagedQuota>) override {
        BOOST_ERROR("Unexpected identity submission: GetQuotaCommand");
        return SubmitError::InternalError;
    }
    TaskSubmission submit(RequestContext, SetQuotaLimitCommand, Completion<ManagedQuota>) override {
        BOOST_ERROR("Unexpected identity submission: SetQuotaLimitCommand");
        return SubmitError::InternalError;
    }
};
/// 在不应打开流的场景捕获意外传输操作。
class UnexpectedTransferDispatcher final : public TransferDispatcher {
public:
    TaskSubmission submit(RequestContext, OpenDownloadCommand, Completion<OpenedDownload>) override {
        BOOST_ERROR("Unexpected download submission");
        return SubmitError::InternalError;
    }
    TaskSubmission submit(RequestContext, CreateUploadCommand, Completion<UploadCreated>) override {
        BOOST_ERROR("Unexpected upload submission: CreateUploadCommand");
        return SubmitError::InternalError;
    }
    TaskSubmission submit(RequestContext, GetUploadCommand, Completion<UploadView>) override {
        BOOST_ERROR("Unexpected upload submission: GetUploadCommand");
        return SubmitError::InternalError;
    }
    TaskSubmission submit(RequestContext, CancelUploadCommand, Completion<void>) override {
        BOOST_ERROR("Unexpected upload submission: CancelUploadCommand");
        return SubmitError::InternalError;
    }
    TaskSubmission submit(RequestContext, CompleteUploadCommand, Completion<UploadCompletionAccepted>) override {
        BOOST_ERROR("Unexpected upload submission: CompleteUploadCommand");
        return SubmitError::InternalError;
    }
    TaskSubmission submit(RequestContext, PreparePatchCommand, Completion<PatchPreparation>) override {
        BOOST_ERROR("Unexpected upload submission: PreparePatchCommand");
        return SubmitError::InternalError;
    }
    TaskSubmission submit(RequestContext, GetStorageCommand, Completion<StorageView>) override {
        BOOST_ERROR("Unexpected upload submission: GetStorageCommand");
        return SubmitError::InternalError;
    }
    TaskSubmission submit(RequestContext, SetStorageBudgetCommand, Completion<StorageView>) override {
        BOOST_ERROR("Unexpected upload submission: SetStorageBudgetCommand");
        return SubmitError::InternalError;
    }
};
/// 让误投至文件管理端口的请求立即暴露。
class UnexpectedDriveDispatcher final : public DriveDispatcher {
public:
    TaskSubmission submit(RequestContext, UpdateNodeCommand, Completion<NodeDetails>) override {
        BOOST_ERROR("Unexpected drive submission: UpdateNodeCommand");
        return SubmitError::InternalError;
    }
    TaskSubmission submit(RequestContext, CopyNodeCommand, Completion<NodeDetails>) override {
        BOOST_ERROR("Unexpected drive submission: CopyNodeCommand");
        return SubmitError::InternalError;
    }
    TaskSubmission submit(RequestContext, TrashNodeCommand, Completion<TrashView>) override {
        BOOST_ERROR("Unexpected drive submission: TrashNodeCommand");
        return SubmitError::InternalError;
    }
    TaskSubmission submit(RequestContext, PurgeTrashCommand, Completion<void>) override {
        BOOST_ERROR("Unexpected drive submission: PurgeTrashCommand");
        return SubmitError::InternalError;
    }
};
inline const auto browseInstance = InstanceId::parse("70000000-0000-4000-8000-000000000001").value();
/// 构造带调用者、查询上下文和末项位置的续页样本。
template <class F, class Id>
BoundListingCursor<F, Id> listingCursor(UserId user, ListingScope scope, ListingOrder<F> order, ListingKey key, Id id,
                                        std::optional<SpaceId> space = {}, std::optional<NodeId> parent = {},
                                        std::optional<NodeId> root = {}, std::optional<SearchText> search = {},
                                        std::optional<UtcTime> asOf = {}) {
    return { { browseInstance, user, scope, space, parent, root, search, asOf }, order, PageSize::from(100).value(), { std::move(key), id } };
}
/// 控制单流额度和可选共享余额，保留一次待唤醒通知。
struct CreditGate {
    std::size_t available = kTransferBlockBytes;
    std::size_t charged = 0;
    std::shared_ptr<std::size_t> sharedBytes;
    bool cancelled = false;
    std::function<void()> wake;
    /// 先移出待执行回调再唤醒，允许回调内再次申请额度。
    void resume(std::size_t credit) {
        available = credit;
        auto callback = std::move(wake);
        if (callback) callback();
    }
};
/// 记录实际结算量，禁止上一笔尚未结算就再次借用。
class GateAllowance final : public TransferByteAllowance {
public:
    explicit GateAllowance(std::shared_ptr<CreditGate> gate) : gate_(std::move(gate)) {}
    std::size_t acquire(std::size_t wanted, std::function<void()> wake) override {
        BOOST_REQUIRE(!gate_->wake && !grant_ && !gate_->cancelled);
        grant_ = std::min(wanted, gate_->available);
        if (gate_->sharedBytes) grant_ = std::min(grant_, *gate_->sharedBytes);
        if (!grant_) gate_->wake = std::move(wake);
        return grant_;
    }
    /// 只扣除已接纳部分，未使用的授权不消耗共享余额。
    void settle(std::size_t accepted) override {
        BOOST_REQUIRE(accepted <= grant_);
        if (gate_->sharedBytes) *gate_->sharedBytes -= accepted;
        gate_->charged += accepted;
        grant_ = 0;
    }
    void cancel() override {
        gate_->cancelled = true;
        gate_->wake = {};
        grant_ = 0;
    }

private:
    std::shared_ptr<CreditGate> gate_;
    std::size_t grant_ = 0;
};
/// 将各策略命令分派给用例设置的回调，另持有容量和管理员资源替身。
struct PolicyFixture final : TransferPolicyDispatcher {
    anof::testing::ShareDispatcherFixture shares;
    anof::testing::ShareActionDispatcherFixture actions;
    anof::testing::HistoryDeletionDispatcherFixture deletion;
    anof::testing::ActivityFixture activity;
    anof::testing::SessionManagementFixture sessions;
    anof::testing::OverviewDispatcherFixture overview;
    anof::testing::TransferCapacityDispatcherFixture capacity;
    anof::testing::AdminResourceDispatcherFixture resources;
    std::function<TaskSubmission(RequestContext, GetUploadConcurrency, Completion<UploadConcurrencyView>)> getUploadConcurrency;
    TaskSubmission submit(RequestContext ctx, GetUploadConcurrency cmd,
                          Completion<UploadConcurrencyView> done) override {
        return getUploadConcurrency(ctx, std::move(cmd), std::move(done));
    }
    std::function<TaskSubmission(RequestContext, SetUploadConcurrency, Completion<UploadConcurrencyView>)> setUploadConcurrency;
    TaskSubmission submit(RequestContext ctx, SetUploadConcurrency cmd,
                          Completion<UploadConcurrencyView> done) override {
        return setUploadConcurrency(ctx, std::move(cmd), std::move(done));
    }
    std::function<TaskSubmission(RequestContext, GetRateDefaults, Completion<RateDefaultsView>)> getRateDefaults;
    TaskSubmission submit(RequestContext ctx, GetRateDefaults cmd, Completion<RateDefaultsView> done) override {
        return getRateDefaults(ctx, std::move(cmd), std::move(done));
    }
    std::function<TaskSubmission(RequestContext, SetRateDefaults, Completion<RateDefaultsView>)> setRateDefaults;
    TaskSubmission submit(RequestContext ctx, SetRateDefaults cmd, Completion<RateDefaultsView> done) override {
        return setRateDefaults(ctx, std::move(cmd), std::move(done));
    }
    std::function<TaskSubmission(RequestContext, GetUserRates, Completion<UserRatesView>)> getUserRates;
    TaskSubmission submit(RequestContext ctx, GetUserRates cmd, Completion<UserRatesView> done) override {
        return getUserRates(ctx, std::move(cmd), std::move(done));
    }
    std::function<TaskSubmission(RequestContext, SetUserRates, Completion<UserRatesView>)> setUserRates;
    TaskSubmission submit(RequestContext ctx, SetUserRates cmd, Completion<UserRatesView> done) override {
        return setUserRates(ctx, std::move(cmd), std::move(done));
    }
};
/// 通过载荷到标签的映射模拟游标认证与故障，不能用于生产签名。
class CursorFixture final : public CursorAuthenticator {
public:
    mutable std::map<std::string, CursorTag> tags;
    mutable std::size_t serial = 0;
    std::optional<ErrorCode> error;
    Result<CursorTag> sign(std::string_view p) const override {
        if (error) return *error;
        auto [it, inserted] = tags.emplace(std::string(p), CursorTag{});
        if (inserted) {
            auto n = ++serial;
            for (std::size_t i = 0; i < sizeof(n); ++i) it->second[i] = static_cast<std::uint8_t>(n >> (8 * i));
        }
        return it->second;
    }
    Result<bool> verify(std::string_view p, const CursorTag& tag) const override {
        if (error) return *error;
        auto it = tags.find(std::string(p));
        return it != tags.end() && it->second == tag;
    }
};
/// 捕获应经其他调度器处理的浏览调用。
class UnexpectedBrowseDispatcher final : public BrowseDispatcher {
public:
    TaskSubmission submit(RequestContext, BrowseChildrenCommand, Completion<BrowseNodePage>) override {
        BOOST_ERROR("Unexpected browse submission: BrowseChildrenCommand");
        return SubmitError::InternalError;
    }
    TaskSubmission submit(RequestContext, BrowseSearchCommand, Completion<BrowseNodePage>) override {
        BOOST_ERROR("Unexpected browse submission: BrowseSearchCommand");
        return SubmitError::InternalError;
    }
    TaskSubmission submit(RequestContext, BrowseTrashCommand, Completion<BrowseTrashPage>) override {
        BOOST_ERROR("Unexpected browse submission: BrowseTrashCommand");
        return SubmitError::InternalError;
    }
    TaskSubmission submit(RequestContext, BrowseUsersCommand, Completion<BrowseUserPage>) override {
        BOOST_ERROR("Unexpected browse submission: BrowseUsersCommand");
        return SubmitError::InternalError;
    }
    TaskSubmission submit(RequestContext, BrowseInvitesCommand, Completion<InviteListingPage>) override {
        BOOST_ERROR("Unexpected browse submission: BrowseInvitesCommand");
        return SubmitError::InternalError;
    }
    TaskSubmission submit(RequestContext, BrowseUploadsCommand, Completion<BrowseUploadPage>) override {
        BOOST_ERROR("Unexpected browse submission: BrowseUploadsCommand");
        return SubmitError::InternalError;
    }
    TaskSubmission submit(RequestContext, GetUploadHistoryCommand, Completion<UploadHistoryView>) override {
        BOOST_ERROR("Unexpected browse submission: GetUploadHistoryCommand");
        return SubmitError::InternalError;
    }
    TaskSubmission submit(RequestContext, FindUploadHistoryCommand, Completion<UploadHistoryView>) override {
        BOOST_ERROR("Unexpected browse submission: FindUploadHistoryCommand");
        return SubmitError::InternalError;
    }
    TaskSubmission submit(RequestContext, GetHistoricalTrashCommand, Completion<HistoricalTrashView>) override {
        BOOST_ERROR("Unexpected browse submission: GetHistoricalTrashCommand");
        return SubmitError::InternalError;
    }
    TaskSubmission submit(RequestContext, RestoreOriginalPathCommand, Completion<NodeDetails>) override {
        BOOST_ERROR("Unexpected browse submission: RestoreOriginalPathCommand");
        return SubmitError::InternalError;
    }
};
/// 为测试建立回环连接，分次读取到有界缓冲。
/// 实例独占描述符，不应复制。
struct Client {
    int fd;
    std::string bytes;
    bool eof = false;
    const std::size_t responseLimit;
    explicit Client(const InetAddress& address, std::size_t limit = 256 * 1024)
        : fd(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0)), responseLimit(limit) {
        if (fd < 0) throw std::runtime_error("socket failed");
        if (::connect(fd, address.getSockAddr(), sizeof(sockaddr_in)) != 0) {
            ::close(fd);
            throw std::runtime_error("connect failed");
        }
    }
    ~Client() { ::close(fd); }
    /// 向回环连接发送一条小请求，要求一次写入全部字节，短写直接判为夹具失败。
    void send(const std::string& text) {
        const auto sent = ::send(fd, text.data(), text.size(), MSG_NOSIGNAL | MSG_DONTWAIT);
        BOOST_REQUIRE_EQUAL(sent, static_cast<ssize_t>(text.size()));
    }
    /// 非阻塞地读到暂时无数据，区分稍后继续与连接已结束。
    void read() {
        char buffer[4096];
        for (;;) {
            const auto n = ::recv(fd, buffer, sizeof buffer, MSG_DONTWAIT);
            if (n > 0) {
                bytes.append(buffer, static_cast<std::size_t>(n));
                if (bytes.size() > responseLimit) throw std::runtime_error("test response limit exceeded");
            } else if (n == 0 || (n < 0 && errno == ECONNRESET)) {
                eof = true;
                return;
            } else if (errno == EINTR)
                continue;
            else if (errno == EAGAIN || errno == EWOULDBLOCK)
                return;
            else
                throw std::runtime_error("recv failed");
        }
    }
};

}  // namespace anof::http::testing
