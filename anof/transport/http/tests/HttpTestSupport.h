#pragma once
#include <tests/support/AdminResourceDispatcherFixture.h>
#include <tests/support/TransferCapacityDispatcherFixture.h>
#include <anof/application/ports/AccountDeletionDispatcher.h>
#include <anof/transport/http/BrowseProtocol.h>
#include <anof/transport/http/HttpApi.h>
#include <sys/socket.h>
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
class Identity final : public RequestIdentity {
public:
    RequestId forExchange(std::uint64_t connection, std::uint64_t request) const override {
        char value[37];
        std::snprintf(value, sizeof value, "%08x-0000-4000-8000-%012llx", static_cast<unsigned>(connection), static_cast<unsigned long long>(request));
        return RequestId::parse(value).value();
    }
};
class Codec final : public SessionTokenCodec {
public:
    mutable int calls = 0;
    Result<SessionDigest> digestBearer(std::string_view token) const override {
        ++calls;
        if (token != "test-token") return ErrorCode::Unauthenticated;
        return SessionDigest(SessionDigest::Bytes{});
    }
};
// 现有 mkdir/health 不应提交身份任务；误调用立即使测试失败。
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
template <class F, class Id>
BoundListingCursor<F, Id> listingCursor(UserId user, ListingScope scope, ListingOrder<F> order, ListingKey key, Id id,
                                        std::optional<SpaceId> space = {}, std::optional<NodeId> parent = {}, std::optional<NodeId> root = {}, std::optional<SearchText> search = {}, std::optional<UtcTime> asOf = {}) {
    return { { browseInstance, user, scope, space, parent, root, search, asOf }, order, PageSize::from(100).value(), { std::move(key), id } };
}
// 仅测试使用：保留原始payload映射，模拟签名失效、密钥轮换和运行错误；不提供生产密码学。
struct CreditGate {
    std::size_t available = kTransferBlockBytes;
    std::size_t charged = 0;
    std::shared_ptr<std::size_t> sharedBytes;
    bool cancelled = false;
    std::function<void()> wake;
    void resume(std::size_t credit) {
        available = credit;
        auto callback = std::move(wake);
        if (callback) callback();
    }
};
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
    void settle(std::size_t accepted) override {
        BOOST_REQUIRE(accepted <= grant_);
        if (gate_->sharedBytes) *gate_->sharedBytes -= accepted;
        gate_->charged += accepted;
        grant_ = 0;
    }
    void cancel() override { gate_->cancelled = true; gate_->wake = {}; grant_ = 0; }
private:
    std::shared_ptr<CreditGate> gate_;
    std::size_t grant_ = 0;
};
struct PolicyFixture final : TransferPolicyDispatcher {
    anof::testing::TransferCapacityDispatcherFixture capacity;
    anof::testing::AdminResourceDispatcherFixture resources;
    std::function<TaskSubmission(RequestContext, GetUploadConcurrency, Completion<UploadConcurrencyView>)> getUploadConcurrency;
    TaskSubmission submit(RequestContext ctx, GetUploadConcurrency cmd, Completion<UploadConcurrencyView> done) override { return getUploadConcurrency(ctx, std::move(cmd), std::move(done)); }
    std::function<TaskSubmission(RequestContext, SetUploadConcurrency, Completion<UploadConcurrencyView>)> setUploadConcurrency;
    TaskSubmission submit(RequestContext ctx, SetUploadConcurrency cmd, Completion<UploadConcurrencyView> done) override { return setUploadConcurrency(ctx, std::move(cmd), std::move(done)); }
    std::function<TaskSubmission(RequestContext, GetRateDefaults, Completion<RateDefaultsView>)> getRateDefaults;
    TaskSubmission submit(RequestContext ctx, GetRateDefaults cmd, Completion<RateDefaultsView> done) override { return getRateDefaults(ctx, std::move(cmd), std::move(done)); }
    std::function<TaskSubmission(RequestContext, SetRateDefaults, Completion<RateDefaultsView>)> setRateDefaults;
    TaskSubmission submit(RequestContext ctx, SetRateDefaults cmd, Completion<RateDefaultsView> done) override { return setRateDefaults(ctx, std::move(cmd), std::move(done)); }
    std::function<TaskSubmission(RequestContext, GetUserRates, Completion<UserRatesView>)> getUserRates;
    TaskSubmission submit(RequestContext ctx, GetUserRates cmd, Completion<UserRatesView> done) override { return getUserRates(ctx, std::move(cmd), std::move(done)); }
    std::function<TaskSubmission(RequestContext, SetUserRates, Completion<UserRatesView>)> setUserRates;
    TaskSubmission submit(RequestContext ctx, SetUserRates cmd, Completion<UserRatesView> done) override { return setUserRates(ctx, std::move(cmd), std::move(done)); }
};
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
    TaskSubmission submit(RequestContext, HideUploadHistoryCommand, Completion<UploadHistoryVisibility>) override {
        BOOST_ERROR("Unexpected browse submission: HideUploadHistoryCommand");
        return SubmitError::InternalError;
    }
    TaskSubmission submit(RequestContext, RestoreOriginalPathCommand, Completion<NodeDetails>) override {
        BOOST_ERROR("Unexpected browse submission: RestoreOriginalPathCommand");
        return SubmitError::InternalError;
    }
};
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
    void send(const std::string& text) {
        const auto sent = ::send(fd, text.data(), text.size(), MSG_NOSIGNAL | MSG_DONTWAIT);
        BOOST_REQUIRE_EQUAL(sent, static_cast<ssize_t>(text.size()));
    }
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
