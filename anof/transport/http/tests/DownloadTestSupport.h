// 为内容请求控制异步打开、范围读取、网络背压与同步取消。

#include <tests/support/BatchDispatcherFixture.h>
#include <tests/support/InviteHistoryFixture.h>
#pragma once
#include <anof/transport/http/internal/DownloadState.h>

#include "UploadTestSupport.h"
namespace anof::http::internal {
/// 向组件测试提供下载发送进度和背压状态的只读视图，不改变 writer 的行为。
struct DownloadStateTestAccess {
    static bool writeBlocked(const DownloadState& s) { return s.waiting_ == DownloadState::Wait::Write; }
    static std::size_t sent(const DownloadState& s) { return s.sent_; }
    static std::size_t pending(const DownloadState& s) { return s.buffer_ ? s.buffer_->size - s.blockOffset_ : 0; }
};
}  // namespace anof::http::internal
namespace anof::http::testing {
inline const std::string contentPath = "/api/v1/nodes/" + uploadParent.toString() + "/content";
inline DownloadDescriptor descriptor(std::int64_t size = 100000) {
    return { uploadParent,
             "家庭 ;\"%.txt",
             { BlobId::parse("90000000-0000-4000-8000-000000000001").value(), FileLength::from(size).value(),
               Sha256::parse(std::string(64, 'a')).value() } };
}
/// 保存请求范围与唯一缓冲，控制异步读完成和运行时撤销。
struct ReadGate {
    EventLoop& loop;
    // 指定样本时按原文偏移取字节，未指定时沿用循环字母序列。
    std::string sample;
    OwnedTransferBlock buffer;
    TransferBlock* original = nullptr;
    Completion<OwnedTransferBlock> callback;
    std::function<void()> cancellation;
    std::shared_ptr<UploadJob> task;
    std::size_t pulls = 0, consumedBytes = 0, unconsumed = 0, requested = 0, delivered = 0;
    std::uint64_t offset = 0;
    bool autoRead = false, cancelled = false, destroyed = false, immediateCancel = false, cancelOnConsume = false;
    std::optional<SubmitError> rejection;
    explicit ReadGate(EventLoop& owner) : loop(owner) {}
    /// 交回模拟数据，可在读完成时注入错误或短读。
    void deliver(std::optional<ErrorCode> error = {}, bool shortRead = false) {
        BOOST_REQUIRE(callback);
        BOOST_REQUIRE(buffer);
        for (std::size_t i = 0; i < requested; ++i)
            buffer->bytes[i] = sample.empty() ? static_cast<std::uint8_t>('a' + (offset + i) % 26)
                                              : static_cast<std::uint8_t>(sample.at(offset + i));
        buffer->size = requested - (shortRead ? 1 : 0);
        unconsumed = buffer->size;
        auto cb = std::move(callback);
        auto owned = std::make_shared<OwnedTransferBlock>(std::move(buffer));
        auto work = task;
        loop.queueInLoop([this, cb = std::move(cb), owned, work, error]() mutable {
            work->delivered = true;
            ++delivered;
            if (error)
                cb({ work->id, Result<OwnedTransferBlock>(*error) });
            else
                cb({ work->id, Result<OwnedTransferBlock>(std::move(*owned)) });
        });
    }
    /// 从执行器一侧触发已安装的取消通知。
    void cancelFromRuntime() {
        cancelled = true;
        auto notify = cancellation;
        if (notify) notify();
    }
};
/// 检查单块在途约束并累计 writer 实际消费量。
class GateDownload final : public anof::DownloadStream {
public:
    std::shared_ptr<ReadGate> gate;
    explicit GateDownload(std::shared_ptr<ReadGate> value) : gate(std::move(value)) {}
    ~GateDownload() override {
        cancel();
        gate->destroyed = true;
    }
    /// 按调用方指定的位置和长度记录读取，等待用例归还缓冲。
    TaskSubmission pull(UploadOffset offset, std::size_t count, OwnedTransferBlock& block, Completion<OwnedTransferBlock> cb) override {
        gate->loop.assertInLoopThread();
        BOOST_REQUIRE(!gate->callback && !gate->buffer && gate->unconsumed == 0);
        BOOST_REQUIRE(block && count > 0 && count <= kTransferBlockBytes);
        if (gate->rejection) return *gate->rejection;
        if (!gate->original) gate->original = block.get();
        BOOST_CHECK(gate->original == block.get());
        ++gate->pulls;
        gate->requested = count;
        gate->offset = static_cast<std::uint64_t>(offset.value());
        gate->callback = std::move(cb);
        gate->buffer = std::move(block);
        gate->task = std::make_shared<UploadTypedJob<int, void>>(
            RequestContext{ { SessionDigest(SessionDigest::Bytes{}), CredentialMode::Bearer },
                            Identity{}.forExchange(1, 1) },
            0, [](auto) {});
        gate->task->id = 100 + gate->pulls;
        gate->task->running = true;
        auto result = AcceptedTask{ std::make_unique<UploadHandle>(gate->task) };
        if (gate->autoRead) gate->deliver();
        return result;
    }
    /// 允许在报告进展时同步撤销流，覆盖回调重入。
    void consumed(std::size_t count) noexcept override {
        BOOST_CHECK(count > 0 && count <= gate->unconsumed);
        gate->consumedBytes += count;
        gate->unconsumed -= count;
        if (gate->cancelOnConsume) gate->cancelFromRuntime();
    }
    void setCancellationCallback(std::function<void()> cb) override {
        gate->cancellation = std::move(cb);
        if (gate->immediateCancel && gate->cancellation) gate->cancelFromRuntime();
    }
    void cancel() noexcept override { gate->cancelled = true; }
};
/// 在回环服务中控制下载打开与读取，支持完整 HTTP 路由和直接驱动下载组件两种方式。
/// 测试可以推迟归还读取缓冲。析构时停止服务并交付未完成的任务和读取回调，再销毁循环。
class DownloadFixture {
public:
    EventLoop loop;
    Codec codec;
    Identity identity;
    UnexpectedIdentityDispatcher identities;
    UploadFake dispatcher{ loop };
    bool ready = true, stopped = false;
    std::size_t finished = 0;
    std::vector<std::shared_ptr<ReadGate>> gates;
    std::weak_ptr<internal::DownloadState> state;
    UnexpectedDriveDispatcher drives;
    anof::testing::BatchDispatcherFixture batches;
    anof::testing::InviteHistoryDispatcherFixture invitesDispatcher;
    PolicyFixture policy;
    CursorFixture cursors;
    UnexpectedBrowseDispatcher unexpectedBrowse;
    HttpApi api;
    HttpServer server{ &loop, InetAddress(0, true), "download-test" };
    explicit DownloadFixture(HttpApiOptions options = {}, bool component = false)
        : api(
              codec, identity, [this] { return ready; },
              [](auto, const auto&, const auto&) -> HttpStreamCallbacks {
                  BOOST_ERROR("Unexpected mkdir");
                  return {};
              },
              identities, invitesDispatcher, identities, dispatcher, drives, unexpectedBrowse, batches, batches, policy,
              policy.capacity, policy.resources, policy.shares, policy.actions, policy.deletion, policy.overview, cursors,
              developmentConfiguration(), policy.sessions, policy.activity, {}, { {}, [this](auto) { ++finished; } }, options) {
        if (!component)
            api.configure(server);
        else {
            // 独立组件服务器使用同一生产状态和真实 writer，读取控制状态以证实 WouldBlock。
            server.setHttpStreamCallback([this](const auto& request, const auto& writer) {
                auto value = std::make_shared<internal::DownloadState>(
                    dispatcher,
                    RequestContext{ { SessionDigest(SessionDigest::Bytes{}), CredentialMode::Bearer },
                                    identity.forExchange(1, 1) },
                    OpenDownloadCommand{ uploadParent, request.method() == HttpRequest::kHead,
                                         request.path().find("/preview") != std::string_view::npos ? ContentPurpose::Preview : ContentPurpose::Attachment },
                    request.headers(),
                    [this] { return ready; }, writer);
                state = value;
                return value->callbacks();
            });
            HttpOutputLimits limits;
            limits.highWaterBytes = 65536;
            server.setOutputLimits(limits);
        }
        server.start();
    }
    void until(const std::function<bool()>& done, const char* file = __builtin_FILE(), int line = __builtin_LINE()) {
        BOOST_REQUIRE(anof::test::waitFor(loop, done, 3, file, line));
    }
    ~DownloadFixture() {
        server.stop(0, [this] { stopped = true; });
        for (auto& job : dispatcher.jobs) dispatcher.release(job);
        for (auto& gate : gates)
            if (gate->callback) gate->deliver(ErrorCode::InternalError);
        until([&] {
            if (!stopped || dispatcher.deliveries != dispatcher.jobs.size()) return false;
            for (auto& gate : gates)
                if (gate->task && !gate->task->delivered) return false;
            return true;
        });
    }
    auto job(std::size_t index = 0) {
        auto value = std::dynamic_pointer_cast<UploadTypedJob<OpenDownloadCommand, OpenedDownload>>(dispatcher.jobs.at(index));
        BOOST_REQUIRE(value);
        return value;
    }
    /// 分别构造只含描述的 HEAD 结果和拥有流及额度的 GET 结果。
    std::shared_ptr<ReadGate> open(DownloadDescriptor value = descriptor(), std::size_t index = 0,
                                   bool automatic = false,
                                   std::shared_ptr<CreditGate> credit = std::make_shared<CreditGate>()) {
        auto gate = std::make_shared<ReadGate>(loop);
        gates.push_back(gate);
        gate->autoRead = automatic;
        auto work = job(index);
        work->running = true;
        work->result.emplace(OpenedDownload{
            std::move(value), work->command.metadataOnly ? nullptr : std::make_unique<GateDownload>(gate),
            work->command.metadataOnly ? nullptr : std::make_unique<GateAllowance>(credit),
            work->command.purpose == ContentPurpose::Preview ? ContentPresentation{ PreviewType::PlainText } : ContentPresentation{ Attachment{} } });
        dispatcher.release(work);
        return gate;
    }
    std::string exchange(std::string input) {
        Client client(server.listenAddress());
        client.send(input);
        until([&] {client.read();return client.eof; });
        return client.bytes;
    }
};
inline std::string contentRequest(std::string headers = {}, bool head = false, bool close = true) {
    return uploadRequest(head ? "HEAD" : "GET", contentPath, {}, std::move(headers), close);
}
}  // namespace anof::http::testing
