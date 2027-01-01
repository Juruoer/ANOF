// 以回环下载和可控读取流验证短写、等待额度及中止清理。

#define BOOST_TEST_MODULE DownloadHandlers
#include <iostream>
#include <nlohmann/json.hpp>

#include "DownloadTestSupport.h"
using namespace anof;
using namespace anof::http;
using namespace anof::http::testing;
namespace {
void status(const std::string& wire, int code) {
    BOOST_CHECK_MESSAGE(wire.find("HTTP/1.1 " + std::to_string(code) + " ") == 0, wire.substr(0, 1024));
}
std::string body(const std::string& wire) {
    auto p = wire.find("\r\n\r\n");
    return p == std::string::npos ? std::string{} : wire.substr(p + 4);
}
const std::string previewPath = "/api/v1/nodes/" + uploadParent.toString() + "/preview";
const std::string etag = "\"sha256-" + std::string(64, 'a') + "\"";
/// 发出内容请求并等待打开任务入队，不提前交付文件描述。
void submitted(DownloadFixture& f, Client& c, std::string input = contentRequest()) {
    const auto count = f.dispatcher.jobs.size();
    c.send(input);
    f.until([&] { return f.dispatcher.jobs.size() == count + 1; });
}
}  // namespace
// 逐块延后读取时只复用一个缓冲，累计消费等于实际输出。
BOOST_AUTO_TEST_CASE(fullGetDelayedReadsReuseOneBlockAndReportExactConsumption) {
    DownloadFixture f;
    Client c(f.server.listenAddress());
    submitted(f, c);
    c.read();
    BOOST_CHECK(c.bytes.empty());
    BOOST_CHECK(!f.job()->command.metadataOnly);
    auto g = f.open();
    f.until([&] { return bool(g->callback); });
    BOOST_CHECK_EQUAL(g->pulls, 1);
    BOOST_CHECK_EQUAL(g->requested, 65536);
    g->deliver();
    f.until([&] {c.read();return g->pulls==2; });
    BOOST_CHECK_EQUAL(g->consumedBytes, 65536);
    BOOST_CHECK_EQUAL(g->offset, 65536);
    BOOST_CHECK_EQUAL(g->requested, 34464);
    g->deliver();
    f.until([&] {c.read();return c.eof; });
    status(c.bytes, 200);
    auto payload = body(c.bytes);
    BOOST_REQUIRE_EQUAL(payload.size(), 100000);
    bool correct = true;
    for (std::size_t i = 0; i < payload.size(); ++i) correct = correct && payload[i] == static_cast<char>('a' + i % 26);
    BOOST_CHECK(correct);
    BOOST_CHECK_EQUAL(g->consumedBytes, 100000);
    BOOST_CHECK(g->cancelled && g->destroyed);
    BOOST_CHECK(!g->cancellation);
    for (auto value : { "Content-Length: 100000", "content-type: application/octet-stream", "accept-ranges: bytes",
                        "cache-control: private,no-store", "x-content-type-options: nosniff",
                        "filename=\"download\"; filename*=UTF-8''%" })
        BOOST_CHECK(c.bytes.find(value) != std::string::npos);
    BOOST_CHECK(c.bytes.find("x-request-id: " + f.job()->context.requestId.toString()) != std::string::npos);
}
// HEAD 和空文件不读取，单范围从求值后的起点开始。
BOOST_AUTO_TEST_CASE(headAndEmptyFileNeverPullAndRangeUsesResolvedOffset) {
    for (int mode = 0; mode < 3; ++mode) {
        DownloadFixture f;
        Client c(f.server.listenAddress());
        submitted(f, c, contentRequest("Range: bytes=2-4\r\n", mode == 0));
        auto g = f.open(descriptor(mode == 1 ? 0 : 100000), 0, true);
        f.until([&] {c.read();return c.eof; });
        status(c.bytes, mode == 2 ? 206 : 200);
        BOOST_CHECK(f.job()->command.metadataOnly == (mode == 0));
        if (mode < 2) {
            BOOST_CHECK(body(c.bytes).empty());
            BOOST_CHECK_EQUAL(g->pulls, 0);
        } else {
            BOOST_CHECK_EQUAL(body(c.bytes), "cde");
            BOOST_CHECK_EQUAL(g->offset, 2);
            BOOST_CHECK_EQUAL(g->consumedBytes, 3);
            BOOST_CHECK(c.bytes.find("content-range: bytes 2-4/100000") != std::string::npos);
        }
    }
}
// 条件已决定无正文时在首次读取前释放流并抑制无关头。
BOOST_AUTO_TEST_CASE(conditionsCancelBeforeAnyPullAndSuppressCorrectHeaders) {
    for (bool head : { false, true })
        for (int mode = 0; mode < 4; ++mode) {
            DownloadFixture f;
            Client c(f.server.listenAddress());
            std::string h = mode == 0 ? "If-None-Match: " + etag + "\r\n" : mode == 1 ? "If-Match: \"other\"\r\n"
                                                                        : mode == 2   ? "If-Match: invalid\r\n"
                                                                                      : "Range: bytes=100000-\r\n";
            submitted(f, c, contentRequest(h, head));
            auto g = f.open();
            f.until([&] {c.read();return c.eof; });
            status(c.bytes, mode == 0 ? 304 : mode == 1 ? 412
                                          : mode == 2   ? 400
                                          : head        ? 200
                                                        : 416);
            BOOST_CHECK_EQUAL(g->pulls, 0);
            if (!head) BOOST_CHECK(g->cancelled && g->destroyed);
            if (head || mode == 0 || mode == 3) BOOST_CHECK(body(c.bytes).empty());
            if (mode == 0)
                for (auto field : { "Content-Length:", "content-type:", "content-disposition:" })
                    BOOST_CHECK(c.bytes.find(field) == std::string::npos);
            if (mode == 3 && !head) {
                BOOST_CHECK(c.bytes.find("Content-Length: 0") != std::string::npos);
                BOOST_CHECK(c.bytes.find("content-range: bytes */100000") != std::string::npos);
            }
        }
}
// 先授权再求值条件，失败时不能用响应头探测文件信息。
BOOST_AUTO_TEST_CASE(authorizedOpenPrecedesConditionAndHiddenMetadataErrors) {
    for (bool head : { false, true })
        for (auto error : { ErrorCode::NotFound, ErrorCode::Unauthenticated, ErrorCode::Forbidden, ErrorCode::InternalError }) {
            DownloadFixture f;
            Client c(f.server.listenAddress());
            submitted(f, c, contentRequest("If-Match: invalid\r\nRange: bytes=100000-\r\n", head));
            auto j = f.job();
            j->result.emplace(error);
            f.dispatcher.release(j);
            f.until([&] {c.read();return c.eof; });
            status(c.bytes, error == ErrorCode::NotFound ? 404 : error == ErrorCode::Unauthenticated ? 401
                                                             : error == ErrorCode::Forbidden         ? 403
                                                                                                     : 500);
            for (auto field : { "etag:", "content-range:", "content-disposition:", "accept-ranges:" })
                BOOST_CHECK(c.bytes.find(field) == std::string::npos);
            BOOST_CHECK(c.bytes.find("content-type: application/json") != std::string::npos);
            BOOST_CHECK(c.bytes.find("Content-Length:") != std::string::npos);
            BOOST_CHECK(body(c.bytes).empty() == head);
        }
}
// 协议或准入拒绝应在打开任务之前结束。
BOOST_AUTO_TEST_CASE(protocolRejectionsAndAdmissionDoNotSubmit) {
    DownloadFixture f;
    status(f.exchange(uploadRequest("GET", contentPath + "?x=1")), 400);
    status(f.exchange(uploadRequest("GET", contentPath, "x")), 413);
    status(f.exchange(contentRequest("Cookie: __Host-anof_session=x\r\n")), 400);
    auto request = contentRequest();
    request.erase(request.find(uploadAuth), uploadAuth.size());
    status(f.exchange(request), 401);
    status(f.exchange(uploadRequest("POST", contentPath)), 405);
    f.ready = false;
    status(f.exchange(contentRequest()), 503);
    f.ready = true;
    for (auto rejection : { SubmitError::QueueFull, SubmitError::Stopping, SubmitError::RateLimited }) {
        f.dispatcher.rejection = rejection;
        status(f.exchange(contentRequest()), rejection == SubmitError::RateLimited ? 429 : 503);
    }
    BOOST_CHECK(f.dispatcher.jobs.empty());
}
// 响应已开始后读取失败、短读或拒绝都只能中止，不能追加 JSON。
BOOST_AUTO_TEST_CASE(readFailuresShortReadsAndRejectionAbortWithoutJson) {
    for (int mode = 0; mode < 4; ++mode) {
        DownloadFixture f;
        Client c(f.server.listenAddress());
        submitted(f, c);
        auto g = f.open();
        if (mode == 0) g->rejection = SubmitError::QueueFull;
        if (mode) {
            f.until([&] { return bool(g->callback); });
            if (mode == 3) {
                g->deliver();
                f.until([&] { return g->pulls == 2; });
            }
            g->deliver(mode == 1 || mode == 3 ? std::optional<ErrorCode>(ErrorCode::InternalError) : std::nullopt, mode == 2);
        }
        f.until([&] {c.read();return c.eof; });
        status(c.bytes, 200);
        BOOST_CHECK(body(c.bytes).size() < 100000);
        BOOST_CHECK(c.bytes.find("\"error\"") == std::string::npos);
        BOOST_CHECK(g->cancelled && g->destroyed);
        BOOST_CHECK_EQUAL(g->consumedBytes, mode == 3 ? 65536 : 0);
    }
}
// 打开或读取期间收到运行时取消，重复清理仍须安全。
BOOST_AUTO_TEST_CASE(runtimeCancellationBeforeStartAndDuringPendingReadIsIdempotent) {
    for (bool immediate : { false, true }) {
        DownloadFixture f;
        Client c(f.server.listenAddress());
        submitted(f, c);
        auto g = f.open();
        g->immediateCancel = immediate;
        if (!immediate) {
            f.until([&] { return bool(g->callback); });
            g->cancelFromRuntime();
            g->cancelFromRuntime();
            g->deliver();
        }
        f.until([&] {c.read();return c.eof&&g->destroyed&&(!g->task||g->task->delivered); });
        BOOST_CHECK_EQUAL(g->consumedBytes, 0);
        BOOST_CHECK_EQUAL(g->pulls, immediate ? 0 : 1);
        BOOST_CHECK(!g->cancellation);
    }
}
// 超时和强停后归还迟到的打开结果及文件块。
BOOST_AUTO_TEST_CASE(timeoutAndForcedStopRetireLateOpenAndReadResults) {
    for (bool timeout : { false, true })
        for (bool reading : { false, true }) {
            HttpApiOptions options;
            options.contentResponseSeconds = 0.04;
            DownloadFixture f(options);
            Client c(f.server.listenAddress());
            submitted(f, c);
            f.job()->running = true;
            std::shared_ptr<ReadGate> g;
            if (reading) {
                g = f.open();
                f.until([&] { return bool(g->callback); });
            }
            if (!timeout) f.server.stop(0, [&] { f.stopped = true; });
            f.until([&] {c.read();return c.eof; });
            auto before = c.bytes;
            if (reading)
                g->deliver();
            else
                g = f.open();
            f.until([&] { return g->destroyed && (!g->task || g->task->delivered); });
            c.read();
            BOOST_CHECK_EQUAL(c.bytes, before);
            BOOST_CHECK(g->cancelled);
            BOOST_CHECK_EQUAL(g->consumedBytes, 0);
        }
}
// 连接断开应分别处理排队打开和运行中的读取。
BOOST_AUTO_TEST_CASE(disconnectCancelsQueuedOpenAndRunningRead) {
    for (bool reading : { false, true }) {
        HttpApiOptions options;
        options.contentResponseSeconds = 0.04;
        DownloadFixture f(options);
        Client c(f.server.listenAddress());
        submitted(f, c);
        std::shared_ptr<ReadGate> g;
        if (reading) {
            g = f.open();
            f.until([&] { return bool(g->callback); });
        }
        ::shutdown(c.fd, SHUT_RDWR);
        f.until([&] { return f.finished == 1; });
        if (reading) {
            g->deliver();
            f.until([&] { return g->task->delivered; });
            BOOST_CHECK(g->cancelled);
        } else
            BOOST_CHECK(f.job()->cancelled);
    }
}
// 宽限期可完成已接纳打开，复用连接不能沿用旧条件。
BOOST_AUTO_TEST_CASE(acceptedOpenCompletesDuringGraceAndKeepAliveDoesNotReuseConditions) {
    DownloadFixture f;
    Client c(f.server.listenAddress());
    submitted(f, c, contentRequest("If-None-Match: " + etag + "\r\n", false, false));
    auto first = f.open();
    f.until([&] {c.read();return c.bytes.find("\r\n\r\n")!=std::string::npos; });
    status(c.bytes, 304);
    auto boundary = c.bytes.size();
    submitted(f, c);
    f.ready = false;
    f.server.stop(0.5, [&] { f.stopped = true; });
    auto second = f.open(descriptor(3), 1, true);
    f.until([&] {c.read();return c.eof&&f.stopped; });
    status(c.bytes.substr(boundary), 200);
    BOOST_CHECK_EQUAL(body(c.bytes.substr(boundary)), "abc");
    BOOST_CHECK_EQUAL(second->consumedBytes, 3);
}
// 真实 writer 受阻时保留未写块尾，恢复和取消都不重复读取。
BOOST_AUTO_TEST_CASE(realWriterWouldBlockRecoveryAndCancellationHoldReturnedBlock) {
    for (auto path : { contentPath, previewPath })
        for (bool cancel : { false, true }) {
            DownloadFixture f({}, true);
            Client c(f.server.listenAddress(), 8 * 1024 * 1024 + 65536);
            submitted(f, c, uploadRequest("GET", path));
            constexpr std::size_t length = 8 * 1024 * 1024;
            auto credit = std::make_shared<CreditGate>();
            auto g = f.open(descriptor(length), 0, true, credit);
            std::size_t sent = 0, pending = 0, pulls = 0;
            // quit不撤销同批回调，内核也可能继续接收；在同一观察点核对所有状态并触发取消。
            f.until([&] {
                auto s = f.state.lock();
                if (!s || !internal::DownloadStateTestAccess::writeBlocked(*s)) return false;
                pending = internal::DownloadStateTestAccess::pending(*s);
                if (!pending) return false;
                sent = internal::DownloadStateTestAccess::sent(*s);
                pulls = g->pulls;
                BOOST_CHECK(sent > 0 && sent < length);
                BOOST_CHECK(pending <= 65536);
                BOOST_CHECK_EQUAL(sent, g->consumedBytes);
                BOOST_CHECK_EQUAL(sent, credit->charged);
                BOOST_CHECK_EQUAL(pending, g->unconsumed);
                BOOST_CHECK(!g->callback && !g->buffer);
                // GateDownload::pull逐次检查unconsumed==0；不能把跨loop迭代计数不变当作无预读证据。
                if (cancel) g->cancelFromRuntime();
                return true;
            });
            std::cout << "real download WouldBlock: accepted=" << sent << " lastAccepted=" << (65536 - pending)
                      << " pending=" << pending << " pulls=" << pulls << " cancel=" << cancel << '\n';
            f.until([&] {c.read();return c.eof; });
            status(c.bytes, 200);
            if (cancel) {
                BOOST_CHECK_EQUAL(g->consumedBytes, sent);
                BOOST_CHECK_EQUAL(g->pulls, pulls);
                BOOST_CHECK(body(c.bytes).size() < length);
            } else {
                BOOST_CHECK_EQUAL(body(c.bytes).size(), length);
                BOOST_CHECK_EQUAL(g->consumedBytes, length);
                BOOST_CHECK_EQUAL(g->pulls, length / 65536);
            }
            BOOST_CHECK(g->destroyed && g->cancelled);
            BOOST_CHECK(!g->cancellation);
        }
}
// 内容响应使用独立期限，超时后可重新获得准入名额。
BOOST_AUTO_TEST_CASE(contentDeadlineIsIndependentOfJsonAndAdmissionSlotReturns) {
    HttpApiOptions options;
    options.maxInFlight = 1;
    options.responseSeconds = 0.01;
    options.contentResponseSeconds = 1;
    DownloadFixture f(options);
    Client c(f.server.listenAddress());
    submitted(f, c);
    status(f.exchange(contentRequest()), 503);
    BOOST_CHECK_EQUAL(f.dispatcher.jobs.size(), 1);
    // 有限事件定时器控制延后 open，跨过 JSON 期限；没有阻塞 sleep。
    bool completed = false;
    f.loop.runAfter(0.04, [&] {f.open(descriptor(3),0,true);completed=true; });
    f.until([&] {c.read();return completed&&c.eof; });
    status(c.bytes, 200);
    BOOST_CHECK_EQUAL(body(c.bytes), "abc");
    Client next(f.server.listenAddress());
    submitted(f, next);
    f.open(descriptor(0), 1);
    f.until([&] {next.read();return next.eof; });
    status(next.bytes, 200);
}
// 启动前发现描述无效应生成错误表示，HEAD 仍不发送正文。
BOOST_AUTO_TEST_CASE(invalidDescriptorBeforeStartUsesJsonAndHeadSuppressesBody) {
    for (bool head : { false, true }) {
        DownloadFixture f;
        Client c(f.server.listenAddress());
        submitted(f, c, contentRequest({}, head));
        auto value = descriptor();
        value.name = "bad\r\nname";
        auto g = f.open(value);
        f.until([&] {c.read();return c.eof; });
        status(c.bytes, 500);
        BOOST_CHECK(body(c.bytes).empty() == head);
        BOOST_CHECK(c.bytes.find("etag:") == std::string::npos);
        BOOST_CHECK_EQUAL(g->pulls, 0);
    }
}
// 报告已消费字节时同步取消，正在使用的流不能提前销毁。
BOOST_AUTO_TEST_CASE(runtimeCancellationMayReenterFromConsumed) {
    DownloadFixture f;
    Client c(f.server.listenAddress());
    submitted(f, c);
    auto g = f.open();
    g->cancelOnConsume = true;
    f.until([&] { return bool(g->callback); });
    g->deliver();
    f.until([&] {c.read();return c.eof; });
    BOOST_CHECK_EQUAL(g->pulls, 1);
    BOOST_CHECK(g->consumedBytes > 0 && g->consumedBytes <= 65536);
    BOOST_CHECK(g->destroyed);
    BOOST_CHECK(!g->cancellation);
}

// 范围请求等候速率额度时不得推进，取消后撤销唤醒。
BOOST_AUTO_TEST_CASE(rangeWaitsForCreditAndDropsWakeOnCancellation) {
    for (bool cancel : { false, true }) {
        DownloadFixture f;
        Client c(f.server.listenAddress());
        submitted(f, c, contentRequest("Range: bytes=2-6\r\n"));
        auto credit = std::make_shared<CreditGate>();
        credit->available = 0;
        auto gate = f.open(descriptor(30), 0, true, credit);
        f.until([&] { return bool(credit->wake); });
        BOOST_CHECK_EQUAL(gate->pulls, 1u);
        BOOST_CHECK_EQUAL(gate->consumedBytes, 0u);
        if (cancel)
            gate->cancelFromRuntime();
        else
            credit->resume(2);
        f.until([&] {c.read();return c.eof; });
        BOOST_CHECK(credit->cancelled && !credit->wake);
        BOOST_CHECK_EQUAL(credit->charged, gate->consumedBytes);
        BOOST_CHECK_EQUAL(credit->charged, cancel ? 0u : 5u);
        if (!cancel) BOOST_CHECK_EQUAL(body(c.bytes), "cdefg");
    }
}

// 个人下载并发满额返回 429，实例拒绝返回 503。
BOOST_AUTO_TEST_CASE(downloadAdmissionDistinguishesAccountAndInstance) {
    DownloadFixture f;
    for (auto [error, http, code] : { std::tuple{ ErrorCode::DownloadConcurrencyLimitReached, 429, "DOWNLOAD_CONCURRENCY_LIMIT_REACHED" },
                                      { ErrorCode::Retryable, 503, "TEMPORARILY_UNAVAILABLE" } }) {
        Client client(f.server.listenAddress());
        submitted(f, client, contentRequest("Range: bytes=2-6\r\n"));
        auto job = f.job(f.dispatcher.jobs.size() - 1);
        job->result.emplace(error);
        f.dispatcher.release(job);
        f.until([&] { client.read(); return client.eof; });
        status(client.bytes, http);
        auto result = nlohmann::json::parse(body(client.bytes))["error"];
        BOOST_CHECK(result["code"] == code);
        BOOST_CHECK(result["details"] == nlohmann::json::object());
    }
}

// 绝对期限或停止到达时清理仍在等待的额度。
BOOST_AUTO_TEST_CASE(downloadDeadlineAndStopCancelPendingAllowance) {
    for (bool stop : { false, true }) {
        DownloadFixture f({ 128, 15, 30, 300, 60, 0.3 });
        Client client(f.server.listenAddress());
        submitted(f, client);
        auto credit = std::make_shared<CreditGate>();
        credit->available = 0;
        auto gate = f.open(descriptor(30), 0, true, credit);
        f.until([&] { return bool(credit->wake); });
        if (stop) f.server.stop(0, [&] { f.stopped = true; });
        f.until([&] { client.read(); return client.eof && credit->cancelled; });
        BOOST_CHECK(!credit->wake);
        BOOST_CHECK_EQUAL(gate->consumedBytes, 0u);
        BOOST_CHECK(body(client.bytes).empty());
    }
}

namespace {
const auto shareKey = anof::testing::sharingId<ShareId>('1');
/// 通过原生 GET 或 HEAD 请求共享文件，默认只送访问令牌，不提交账户。
std::string sharedRequest(std::string headers = {}, bool head = false) {
    return std::string(head ? "HEAD " : "GET ") + "/api/v1/shared/" + shareKey.toString() + "/nodes/" +
           uploadParent.toString() +
           "/content HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\nX-ANOF-Share: " + std::string(43, 'A') +
           "\r\n" + headers + "\r\n";
}
/// 设置单次打开任务，测试显式选择任务完成与客户端断开的顺序。
void prepareShared(DownloadFixture& f, anof::testing::PendingCompletion<OpenedDownload>& pending, bool head = false,
                   bool member = false, ContentPurpose purpose = ContentPurpose::Attachment) {
    f.policy.shares.download = [&pending, head, member, purpose](VisitorContext ctx, OpenSharedDownload cmd,
                                                                 Completion<OpenedDownload> cb) {
        BOOST_CHECK(bool(ctx.account) == member);
        BOOST_CHECK(cmd.purpose == purpose);
        BOOST_CHECK(cmd.access.id == shareKey && cmd.node == uploadParent && cmd.metadataOnly == head);
        return pending.accept(std::move(cb));
    };
}
}  // namespace
// 首次实际写入前停在速率等待，恢复后多块 Range 正文只计一次，新的请求必须重新授权。
BOOST_AUTO_TEST_CASE(sharedRangeNotifiesOnceAfterFirstAcceptedBytes) {
    DownloadFixture f;
    anof::testing::PendingCompletion<OpenedDownload> pending;
    prepareShared(f, pending);
    Client c(f.server.listenAddress());
    c.send(sharedRequest("Range: bytes=1-80000\r\n"));
    f.until([&] { return pending.start(); });
    auto gate = std::make_shared<ReadGate>(f.loop);
    gate->autoRead = true;
    f.gates.push_back(gate);
    auto credit = std::make_shared<CreditGate>();
    credit->available = 0;
    BOOST_REQUIRE(pending.finish(
        OpenedDownload{ descriptor(), std::make_unique<GateDownload>(gate), std::make_unique<GateAllowance>(credit) }));
    f.until([&] { return bool(credit->wake); });
    BOOST_CHECK(f.policy.shares.downloads.empty());
    credit->resume(16384);
    f.until([&] {
        c.read();
        return c.eof;
    });
    status(c.bytes, 206);
    BOOST_CHECK_EQUAL(body(c.bytes).size(), 80000u);
    BOOST_CHECK_EQUAL(credit->charged, 80000u);
    BOOST_REQUIRE_EQUAL(f.policy.shares.downloads.size(), 1u);
    BOOST_CHECK(f.policy.shares.downloads.front() == shareKey);
    anof::testing::PendingCompletion<OpenedDownload> revoked;
    prepareShared(f, revoked, false, true);
    Client retry(f.server.listenAddress());
    retry.send(sharedRequest("Authorization: Bearer test-token\r\nRange: bytes=10-\r\n"));
    f.until([&] { return revoked.start(); });
    BOOST_REQUIRE(revoked.finish(ErrorCode::NotFound));
    f.until([&] {
        retry.read();
        return retry.eof;
    });
    status(retry.bytes, 404);
    BOOST_CHECK_EQUAL(f.policy.shares.downloads.size(), 1u);
}
// HEAD、条件命中、越界和空文件均不报告正文开始，打开后未用的额度须释放。
BOOST_AUTO_TEST_CASE(sharedBodylessPlansNeverNotify) {
    DownloadFixture f;
    for (int code : { 200, 304, 416, 0 }) {
        bool head = code == 200;
        anof::testing::PendingCompletion<OpenedDownload> pending;
        prepareShared(f, pending, head);
        Client c(f.server.listenAddress());
        c.send(sharedRequest(code == 304   ? "If-None-Match: " + etag + "\r\n"
                             : code == 416 ? "Range: bytes=20-\r\n"
                                           : "",
                             head));
        f.until([&] { return pending.start(); });
        auto gate = std::make_shared<ReadGate>(f.loop);
        auto credit = std::make_shared<CreditGate>();
        BOOST_REQUIRE(pending.finish(OpenedDownload{ descriptor(code == 0 ? 0 : 10),
                                                     head ? nullptr : std::make_unique<GateDownload>(gate),
                                                     head ? nullptr : std::make_unique<GateAllowance>(credit) }));
        f.until([&] {
            c.read();
            return c.eof;
        });
        status(c.bytes, code == 0 ? 200 : code);
        BOOST_CHECK(f.policy.shares.downloads.empty() && gate->pulls == 0);
        if (!head) BOOST_CHECK(credit->cancelled && gate->cancelled);
    }
}
// 停机先结束交换，迟到的成功打开仍要释放流和额度。
BOOST_AUTO_TEST_CASE(sharedOpenAfterShutdownReleasesWithoutCounting) {
    DownloadFixture f;
    anof::testing::PendingCompletion<OpenedDownload> pending;
    prepareShared(f, pending);
    Client c(f.server.listenAddress());
    c.send(sharedRequest());
    f.until([&] { return pending.start(); });
    f.server.stop(0, [&] { f.stopped = true; });
    f.until([&] { return f.stopped; });
    auto gate = std::make_shared<ReadGate>(f.loop);
    auto credit = std::make_shared<CreditGate>();
    BOOST_REQUIRE(pending.finish(
        OpenedDownload{ descriptor(), std::make_unique<GateDownload>(gate), std::make_unique<GateAllowance>(credit) }));
    BOOST_CHECK(f.policy.shares.downloads.empty() && gate->cancelled && credit->cancelled);
}

// 每次条件请求均提交预览用途，打开后才选择范围或释放未用额度。
BOOST_AUTO_TEST_CASE(previewConditionalRangeAndEmpty) {
    DownloadFixture f;
    for (auto [headers, expected] : { std::pair{ "", 200 }, { "Range: bytes=2-4\r\n", 206 }, { "If-Match: \"other\"\r\n", 412 }, { "Range: bytes=30-\r\n", 416 }, { "Range: bytes=0-1,3-4\r\n", 200 }, { "Range: bytes=30-\r\nIf-Range: \"other\"\r\n", 200 }, { "Range: bytes=1-\r\n", 0 } }) {
        auto i = f.dispatcher.jobs.size();
        Client c(f.server.listenAddress());
        submitted(f, c, uploadRequest("GET", previewPath, {}, headers));
        BOOST_CHECK(f.job(i)->command.purpose == ContentPurpose::Preview);
        auto credit = std::make_shared<CreditGate>();
        auto gate = f.open(descriptor(expected ? 10 : 0), i, true, credit);
        f.until([&] {c.read();return c.eof; });
        status(c.bytes, expected ? expected : 200);
        BOOST_CHECK(c.bytes.find("filename") == std::string::npos);
        if (expected == 200 || expected == 206)
            BOOST_CHECK(c.bytes.find("cache-control: private, no-store") != std::string::npos);
        if (expected == 206) BOOST_CHECK_EQUAL(body(c.bytes), "cde");
        if (expected == 200) BOOST_CHECK_EQUAL(body(c.bytes), "abcdefghij");
        if (expected == 416) BOOST_CHECK(c.bytes.find("content-range: bytes */10") != std::string::npos);
        BOOST_CHECK_EQUAL(credit->charged, expected == 206 ? 3u : expected == 200 ? 10u
                                                                                  : 0u);
        BOOST_CHECK(credit->cancelled && gate->cancelled);
    }
    auto i = f.dispatcher.jobs.size();
    Client c(f.server.listenAddress());
    submitted(f, c, uploadRequest("GET", previewPath, {}, "If-None-Match: " + etag + "\r\n"));
    auto gate = f.open(descriptor(), i);
    f.until([&] {c.read();return c.eof; });
    status(c.bytes, 304);
    BOOST_CHECK(!gate->pulls && gate->cancelled && body(c.bytes).empty());
    BOOST_CHECK(c.bytes.find("etag: " + etag) != std::string::npos);
    BOOST_CHECK(c.bytes.find("cache-control: private, no-store") != std::string::npos);
    status(f.exchange(uploadRequest("GET", previewPath + "?token=secret")), 400);
    status(f.exchange(uploadRequest("GET", previewPath, "x")), 413);
    BOOST_CHECK_EQUAL(f.dispatcher.jobs.size(), i + 1);
}
// 授权和探测错误优先于条件及范围。HEAD 的错误只发对应的表示头。
BOOST_AUTO_TEST_CASE(previewErrorsDoNotExposeFileHeaders) {
    DownloadFixture f;
    struct Failure {
        std::optional<ErrorCode> error;
        int status;
        const char* code;
    };
    const Failure cases[] = {
        { ErrorCode::Unauthenticated, 401, "UNAUTHENTICATED" },
        { ErrorCode::Forbidden, 403, "FORBIDDEN" },
        { ErrorCode::NotFound, 404, "NOT_FOUND" },
        { ErrorCode::NotAFile, 409, "NOT_A_FILE" },
        { {}, 415, "PREVIEW_UNSUPPORTED" },
        { ErrorCode::DownloadConcurrencyLimitReached, 429, "DOWNLOAD_CONCURRENCY_LIMIT_REACHED" },
        { ErrorCode::IntegrityError, 500, "INTEGRITY_ERROR" },
        { ErrorCode::Retryable, 503, "TEMPORARILY_UNAVAILABLE" }
    };
    for (bool head : { false, true }) {
        for (const auto& failure : cases) {
            auto i = f.dispatcher.jobs.size();
            Client c(f.server.listenAddress());
            const auto conditions = "If-None-Match: " + etag + "\r\nRange: bytes=1-2\r\n";
            submitted(f, c, uploadRequest(head ? "HEAD" : "GET", previewPath, {}, conditions));
            auto job = f.job(i);
            BOOST_CHECK(job->command.metadataOnly == head && job->command.purpose == ContentPurpose::Preview);
            if (failure.error)
                job->result.emplace(*failure.error);
            else
                job->result.emplace(OpenedDownload{ descriptor(), nullptr, nullptr, PreviewUnsupported{} });
            f.dispatcher.release(job);
            f.until([&] { c.read(); return c.eof; });
            status(c.bytes, failure.status);
            for (auto key : { "etag:", "content-disposition:", "content-range:", "accept-ranges:",
                              "Content-Length: 100000", "retry-after:" })
                BOOST_CHECK(c.bytes.find(key) == std::string::npos);
            if (head)
                BOOST_CHECK(body(c.bytes).empty());
            else
                BOOST_CHECK(nlohmann::json::parse(body(c.bytes))["error"]["code"] == failure.code);
        }
    }
}
// 打开返回的用途不匹配或拒绝预览却携带资源时，不发送文件并立即清理。
BOOST_AUTO_TEST_CASE(previewInvalidOpenResultsCancelBothResources) {
    DownloadFixture f;
    for (auto path : { contentPath, previewPath }) {
        for (bool unsupported : { false, true }) {
            auto i = f.dispatcher.jobs.size();
            Client c(f.server.listenAddress());
            submitted(f, c, uploadRequest("GET", path));
            auto job = f.job(i);
            auto gate = std::make_shared<ReadGate>(f.loop);
            auto credit = std::make_shared<CreditGate>();
            OpenedDownload opened{ descriptor(), std::make_unique<GateDownload>(gate),
                                   std::make_unique<GateAllowance>(credit) };
            if (unsupported)
                opened.presentation = PreviewUnsupported{};
            else if (path == contentPath)
                opened.presentation = PreviewType::Jpeg;
            job->result.emplace(std::move(opened));
            f.dispatcher.release(job);
            f.until([&] { c.read(); return c.eof; });
            status(c.bytes, 500);
            BOOST_CHECK(gate->cancelled && credit->cancelled && !gate->pulls);
            BOOST_CHECK(c.bytes.find("content-disposition:") == std::string::npos);
        }
    }
}
namespace {
std::string sharedPreview(bool head = false) {
    auto input = sharedRequest("Range: bytes=7-10\r\n", head);
    input.replace(input.find("/content"), 8, "/preview");
    return input;
}
}  // namespace
// 等待额度后分享预览按原文偏移发送，HEAD 忽略范围，均不计附件下载。
BOOST_AUTO_TEST_CASE(sharedPreviewDoesNotCountAttachmentBytes) {
    DownloadFixture f;
    for (bool head : { true, false }) {
        anof::testing::PendingCompletion<OpenedDownload> pending;
        prepareShared(f, pending, head, false, ContentPurpose::Preview);
        Client c(f.server.listenAddress());
        c.send(sharedPreview(head));
        f.until([&] { return pending.start(); });
        auto gate = std::make_shared<ReadGate>(f.loop);
        gate->autoRead = true;
        auto credit = std::make_shared<CreditGate>();
        credit->available = 0;
        BOOST_REQUIRE(pending.finish(OpenedDownload{ descriptor(30), head ? nullptr : std::make_unique<GateDownload>(gate),
                                                     head ? nullptr : std::make_unique<GateAllowance>(credit), PreviewType::Mp4Video }));
        if (!head) {
            f.until([&] { return bool(credit->wake); });
            credit->resume(2);
        }
        f.until([&] {c.read();return c.eof; });
        status(c.bytes, head ? 200 : 206);
        BOOST_CHECK(c.bytes.find("content-type: video/mp4") != std::string::npos);
        BOOST_CHECK(c.bytes.find(head ? "Content-Length: 30" : "content-range: bytes 7-10/30") != std::string::npos);
        BOOST_CHECK_EQUAL(body(c.bytes), head ? "" : "hijk");
        BOOST_CHECK_EQUAL(credit->charged, head ? 0u : 4u);
        BOOST_CHECK(f.policy.shares.downloads.empty());
    }
}
// 断连或停机先于打开回调，迟到流和额度都须释放且不会重新完成交换。
BOOST_AUTO_TEST_CASE(sharedPreviewRetiresAfterStopOrDisconnect) {
    for (bool stop : { false, true }) {
        // 等待打开时没有网络写事件，读事件也可能暂停。以独立的内容响应期限触发清理。
        HttpApiOptions options;
        if (!stop) options.contentResponseSeconds = 0.12;
        DownloadFixture f(options);
        anof::testing::PendingCompletion<OpenedDownload> pending;
        prepareShared(f, pending, false, false, ContentPurpose::Preview);
        Client c(f.server.listenAddress());
        c.send(sharedPreview());
        f.until([&] { return pending.start(); });
        if (stop)
            f.server.stop(0, [&] { f.stopped = true; });
        else {
            // FIN 仍允许服务器继续发送，使用 RST 模拟连接丢失。
            linger reset{ 1, 0 };
            BOOST_REQUIRE_EQUAL(::setsockopt(c.fd, SOL_SOCKET, SO_LINGER, &reset, sizeof(reset)), 0);
            ::close(c.fd);
            c.fd = -1;
        }
        f.until([&] { return f.finished == 1 && (!stop || f.stopped); });
        auto gate = std::make_shared<ReadGate>(f.loop);
        auto credit = std::make_shared<CreditGate>();
        BOOST_REQUIRE(pending.finish(OpenedDownload{ descriptor(), std::make_unique<GateDownload>(gate),
                                                     std::make_unique<GateAllowance>(credit), PreviewType::Png }));
        BOOST_CHECK(gate->cancelled && credit->cancelled && !gate->pulls && f.policy.shares.downloads.empty());
        BOOST_CHECK_EQUAL(f.finished, 1u);
    }
}

// 第一块已到客户端后复位连接，第二块触发实际写失败，不依赖缩短响应期限。
BOOST_AUTO_TEST_CASE(previewDisconnectDuringBodyReleasesStreamAndAllowance) {
    DownloadFixture f;
    Client c(f.server.listenAddress());
    submitted(f, c, uploadRequest("GET", previewPath));
    auto credit = std::make_shared<CreditGate>();
    constexpr std::size_t length = 16 * kTransferBlockBytes;
    auto gate = f.open(descriptor(length), 0, false, credit);
    f.until([&] { return bool(gate->callback); });
    gate->deliver();
    f.until([&] {
        c.read();
        return gate->pulls == 2 && bool(gate->callback) && body(c.bytes).size() == kTransferBlockBytes;
    });
    status(c.bytes, 200);
    linger reset{ 1, 0 };
    BOOST_REQUIRE_EQUAL(::setsockopt(c.fd, SOL_SOCKET, SO_LINGER, &reset, sizeof(reset)), 0);
    ::close(c.fd);
    c.fd = -1;
    gate->autoRead = true;
    gate->deliver();
    f.until([&] { return f.finished == 1 && gate->destroyed && gate->task->delivered; });
    BOOST_CHECK(gate->cancelled && credit->cancelled);
    BOOST_CHECK(gate->consumedBytes >= kTransferBlockBytes && gate->consumedBytes < length);
    BOOST_CHECK_EQUAL(credit->charged, gate->consumedBytes);
}

namespace {
enum class Access { Owner,
                    Anonymous,
                    Member };

/// 同一输入分别通过账户和分享入口打开，仅替代已授权的文件结果。
std::string previewExchange(DownloadFixture& f, Access access, bool head, const std::string& headers,
                            Result<OpenedDownload> result) {
    Client c(f.server.listenAddress());
    anof::testing::PendingCompletion<OpenedDownload> pending;
    if (access == Access::Owner) {
        const auto i = f.dispatcher.jobs.size();
        submitted(f, c, uploadRequest(head ? "HEAD" : "GET", previewPath, {}, headers));
        auto job = f.job(i);
        BOOST_CHECK(job->command.metadataOnly == head && job->command.purpose == ContentPurpose::Preview);
        job->result.emplace(std::move(result));
        f.dispatcher.release(job);
    } else {
        const bool member = access == Access::Member;
        prepareShared(f, pending, head, member, ContentPurpose::Preview);
        auto input = sharedRequest(headers + (member ? "Authorization: Bearer test-token\r\n" : ""), head);
        input.replace(input.find("/content"), 8, "/preview");
        c.send(input);
        f.until([&] { return pending.start(); });
        BOOST_REQUIRE(pending.finish(std::move(result)));
    }
    f.until([&] { c.read(); return c.eof; });
    BOOST_CHECK(f.policy.shares.downloads.empty());
    return c.bytes;
}
}  // namespace

// 任意字节边界的 Range 必须保留原始 BOM、字节序及半个码元，不得重编码或补前缀。
BOOST_AUTO_TEST_CASE(newPreviewTypesKeepRawByteRanges) {
    DownloadFixture f;
    struct Sample {
        PreviewType type;
        const char* mime;
        std::string data;
    };
    const Sample samples[] = {
        { PreviewType::Utf16Text, "text/plain; charset=utf-16", std::string("\xff\xfe\x41\x00\x3d\xd8\x00\xde", 8) },
        { PreviewType::Utf16Text, "text/plain; charset=utf-16", std::string("\xfe\xff\x00\x41\xd8\x3d\xde\x00", 8) },
        { PreviewType::QuickTimeVideo, "video/quicktime", "ftypqt  " }
    };
    for (auto access : { Access::Owner, Access::Anonymous, Access::Member }) {
        for (const auto& sample : samples) {
            for (auto [head, headers, expected] : {
                     std::tuple{ true, "Range: bytes=3-5\r\n", 200 },
                     { false, "", 200 },
                     { false, "Range: bytes=3-5\r\n", 206 },
                     { false, "Range: bytes=0-2\r\n", 206 },
                     { false, "Range: bytes=3-5\r\nIf-Range: \"other\"\r\n", 200 } }) {
                auto gate = std::make_shared<ReadGate>(f.loop);
                gate->autoRead = true;
                gate->sample = sample.data;
                auto credit = std::make_shared<CreditGate>();
                auto wire = previewExchange(f, access, head, headers,
                                            OpenedDownload{ descriptor(8), head ? nullptr : std::make_unique<GateDownload>(gate),
                                                            head ? nullptr : std::make_unique<GateAllowance>(credit), sample.type });
                status(wire, expected);
                BOOST_CHECK(wire.find(std::string("content-type: ") + sample.mime + "\r\n") != std::string::npos);
                BOOST_CHECK(wire.find("etag: " + etag) != std::string::npos);
                BOOST_CHECK(wire.find("content-disposition: inline\r\n") != std::string::npos);
                BOOST_CHECK(wire.find("x-content-type-options: nosniff") != std::string::npos);
                BOOST_CHECK(wire.find("sandbox; default-src 'none'; frame-ancestors 'none'") != std::string::npos);
                BOOST_CHECK(wire.find("cache-control: private, no-store") != std::string::npos);
                const auto bytes = expected == 200 ? sample.data
                                                   : sample.data.substr(std::string_view(headers).find("0-2") != std::string_view::npos ? 0 : 3, 3);
                BOOST_CHECK(body(wire) == (head ? "" : bytes));
                BOOST_CHECK_EQUAL(credit->charged, head ? 0u : bytes.size());
                BOOST_CHECK(head || (gate->cancelled && credit->cancelled));
            }
        }
    }
}

// 条件命中不能绕过分享授权、准入、存储检查或预览类型识别。
BOOST_AUTO_TEST_CASE(sharedPreviewFailuresAndConditions) {
    DownloadFixture f;
    for (auto access : { Access::Anonymous, Access::Member }) {
        for (bool head : { false, true }) {
            const auto condition = "If-None-Match: " + etag + "\r\n";
            const std::pair<int, ErrorCode> failures[] = {
                { 404, ErrorCode::NotFound },
                { 500, ErrorCode::IntegrityError },
                { 429, ErrorCode::DownloadConcurrencyLimitReached },
                { 503, ErrorCode::Retryable },
            };
            for (auto [code, error] : failures) {
                if (head && code == 429) continue;
                auto wire = previewExchange(f, access, head, condition, error);
                status(wire, code);
                BOOST_CHECK(wire.find("etag:") == std::string::npos);
                BOOST_CHECK(body(wire).empty() == head);
            }
            auto wire = previewExchange(f, access, head, condition,
                                        OpenedDownload{ descriptor(), nullptr, nullptr, PreviewUnsupported{} });
            status(wire, 415);
            BOOST_CHECK(body(wire).empty() == head);
            for (auto [code, headers] : { std::pair{ 304, condition }, { 412, "If-Match: \"other\"\r\n" }, { 416, "Range: bytes=20-\r\n" } }) {
                if (head && code == 416) continue;
                auto gate = std::make_shared<ReadGate>(f.loop);
                auto credit = std::make_shared<CreditGate>();
                wire = previewExchange(f, access, head, headers,
                                       OpenedDownload{ descriptor(8), head ? nullptr : std::make_unique<GateDownload>(gate),
                                                       head ? nullptr : std::make_unique<GateAllowance>(credit),
                                                       PreviewType::QuickTimeVideo });
                status(wire, code);
                BOOST_CHECK(!gate->pulls && !credit->charged);
                BOOST_CHECK(head || (gate->cancelled && credit->cancelled));
                if (head || code != 412) BOOST_CHECK(body(wire).empty());
            }
        }
    }
}
