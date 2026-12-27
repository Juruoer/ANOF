// 通过真实 HTTP 请求控制上传登记、追加、历史和发布的异步时点。

#define BOOST_TEST_MODULE UploadHandlers
#include <nlohmann/json.hpp>

#include "UploadTestSupport.h"
using namespace anof;
using namespace anof::http;
using namespace anof::http::testing;
using Json = nlohmann::json;
namespace {
void status(const std::string& wire, int code) { BOOST_CHECK_MESSAGE(wire.find("HTTP/1.1 " + std::to_string(code) + " ") == 0, wire); }
std::string body(const std::string& wire) { return wire.substr(wire.find("\r\n\r\n") + 4); }
/// 等待指定类型的任务出现后注入结果并核对交换标识。
template <typename C, typename V, typename Value>
std::string complete(UploadFixture& f, std::string request, Value value) {
    const auto index = f.dispatcher.jobs.size();
    Client client(f.server.listenAddress());
    client.send(request);
    f.until([&] { return f.dispatcher.jobs.size() == index + 1; });
    auto job = f.job<C, V>(index);
    BOOST_CHECK(job->context.credential.mode == CredentialMode::Bearer);
    job->result.emplace(std::move(value));
    f.dispatcher.release(job);
    f.until([&] {client.read(); return client.eof; });
    BOOST_CHECK(client.bytes.find("x-request-id: " + job->context.requestId.toString()) != std::string::npos);
    BOOST_CHECK(client.bytes.find("cache-control: no-store") != std::string::npos);
    return client.bytes;
}
}  // namespace
// 区分登记与重放的响应形状，上传 HEAD 不发送正文。
BOOST_AUTO_TEST_CASE(controlRoutesAndHeadRepresentations) {
    UploadFixture f;
    for (auto disposition : { UploadCreateDisposition::Created, UploadCreateDisposition::Existing, UploadCreateDisposition::Creating }) {
        auto u = uploadView();
        auto wire = complete<CreateUploadCommand, UploadCreated>(
            f, uploadRequest("POST", "/api/v1/uploads", createUploadJson(), "Content-Type: application/json\r\n"),
            UploadCreated{ u, disposition });
        status(wire, disposition == UploadCreateDisposition::Created ? 201 : disposition == UploadCreateDisposition::Creating ? 202
                                                                                                                              : 200);
        BOOST_CHECK_EQUAL(Json::parse(body(wire))["id"], uploadId.toString());
    }
    auto wire = complete<FindUploadHistoryCommand, UploadHistoryView>(
        f, uploadRequest("GET", "/api/v1/uploads?limit=1&client_upload_id=" + operationId.toString()), historyView());
    status(wire, 200);
    BOOST_CHECK_EQUAL(Json::parse(body(wire))["items"].size(), 1);
    auto list = f.job<FindUploadHistoryCommand, UploadHistoryView>(3);
    BOOST_CHECK(list->command.clientUploadId == operationId);
    status(complete<GetUploadHistoryCommand, UploadHistoryView>(f, uploadRequest("GET", uploadPath), historyView()), 200);
    wire = complete<GetUploadCommand, UploadView>(f, uploadRequest("HEAD", uploadPath), uploadView());
    status(wire, 200);
    BOOST_CHECK(body(wire).empty());
    BOOST_CHECK(wire.find("Content-Length:") == std::string::npos);
    BOOST_CHECK(wire.find("content-type:") == std::string::npos);
    for (auto h : { "upload-offset: 0", "upload-length: 200000", "upload-state: OPEN",
                    "upload-expires: 1970-01-01T00:00:00.000000Z" })
        BOOST_CHECK(wire.find(h) != std::string::npos);
    wire = complete<GetUploadCommand, UploadView>(f, uploadRequest("HEAD", uploadPath), ErrorCode::NotFound);
    status(wire, 404);
    BOOST_CHECK(body(wire).empty());
    BOOST_CHECK(wire.find("Content-Length:") != std::string::npos);
    BOOST_CHECK(wire.find("content-type: application/json") != std::string::npos);
    wire = complete<CancelUploadCommand, void>(f, uploadRequest("DELETE", uploadPath), Result<void>{});
    status(wire, 204);
    BOOST_CHECK(body(wire).empty());
    wire = complete<CompleteUploadCommand, UploadCompletionAccepted>(
        f, uploadRequest("POST", uploadPath + "/complete", "{}", "Content-Type: application/json\r\n"),
        UploadCompletionAccepted{ uploadView(), UploadCompleteDisposition::Accepted });
    status(wire, 202);
    status(complete<GetStorageCommand, StorageView>(f, uploadRequest("GET", "/api/v1/admin/storage"), storageView()), 200);
    wire = complete<SetStorageBudgetCommand, StorageView>(
        f,
        uploadRequest("PUT", "/api/v1/admin/storage", "{\"content_budget_bytes\":\"0\"}",
                      "Content-Type: application/json\r\nIf-Match: \"storage-" + instanceId.toString() + "-1\"\r\n"),
        storageView());
    status(wire, 200);
    BOOST_CHECK(wire.find("etag: \"storage-" + instanceId.toString() + "-1\"") != std::string::npos);
}
// 准备完成前暂停输入，最后一块归还后才允许确认偏移。
BOOST_AUTO_TEST_CASE(patchPausesUntilPreparationAndRetiresOneOwnedBlockBeforeFinish) {
    UploadFixture f;
    Client client(f.server.listenAddress());
    const std::string payload(150000, 'x');
    const auto input = patchRequest(payload);
    std::size_t sent = 0;
    f.until([&] {
        if (sent < input.size()) {
            const auto count = ::send(client.fd, input.data() + sent, input.size() - sent, MSG_NOSIGNAL | MSG_DONTWAIT);
            if (count > 0)
                sent += static_cast<std::size_t>(count);
            else
                BOOST_REQUIRE(errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR);
        }
        return f.dispatcher.jobs.size() == 1;
    });
    f.until([&] { return f.dispatcher.jobs.size() == 1; });
    auto job = f.job<PreparePatchCommand, PatchPreparation>();
    BOOST_CHECK_EQUAL(job->command.length.value(), 150000);
    client.read();
    BOOST_CHECK(client.bytes.empty());
    auto gate = f.prepare();
    while (gate->bytes < payload.size() || gate->feedCallback) {
        f.until([&] {
            if (sent < input.size()) {
                const auto count = ::send(client.fd, input.data() + sent, input.size() - sent, MSG_NOSIGNAL | MSG_DONTWAIT);
                if (count > 0)
                    sent += static_cast<std::size_t>(count);
                else
                    BOOST_REQUIRE(errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR);
            }
            return static_cast<bool>(gate->feedCallback);
        });
        BOOST_CHECK(gate->buffer);
        BOOST_CHECK_EQUAL(gate->finishes, 0);
        for (std::size_t i = 0; i < gate->buffer->size; ++i) BOOST_REQUIRE(gate->buffer->bytes[i] == 'x');
        gate->deliverFeed();
    }
    f.until([&] { return static_cast<bool>(gate->finishCallback); });
    BOOST_CHECK_EQUAL(gate->bytes, payload.size());
    BOOST_CHECK(gate->feeds >= 3);
    BOOST_CHECK(gate->maxBlock <= 65536);
    client.read();
    BOOST_CHECK(client.bytes.empty());
    BOOST_CHECK_EQUAL(gate->finishes, 1);
    gate->deliverFinish(UploadOffset::from(150000).value());
    f.until([&] {client.read();return client.eof; });
    status(client.bytes, 204);
    BOOST_CHECK(client.bytes.find("upload-offset: 150000") != std::string::npos);
    BOOST_CHECK(body(client.bytes).empty());
    BOOST_CHECK(client.bytes.find("content-type:") == std::string::npos);
}
// 分片送入 PATCH 后复用连接，下一请求不能读到前一段数据。
BOOST_AUTO_TEST_CASE(fragmentedPatchAndKeepAliveIsolation) {
    UploadFixture f;
    Client client(f.server.listenAddress());
    auto request = patchRequest("abcdef", false);
    const auto end = request.find("\r\n\r\n") + 4;
    client.send(request.substr(0, end) + "ab");
    f.until([&] { return f.dispatcher.jobs.size() == 1; });
    auto gate = f.prepare();
    f.until([&] { return static_cast<bool>(gate->feedCallback); });
    BOOST_CHECK_EQUAL(gate->bytes, 2);
    gate->deliverFeed();
    client.send("cdef");
    f.until([&] { return gate->feeds == 2; });
    gate->deliverFeed();
    f.until([&] { return static_cast<bool>(gate->finishCallback); });
    gate->deliverFinish(UploadOffset::from(6).value());
    f.until([&] {client.read();return client.bytes.find("\r\n\r\n")!=std::string::npos; });
    status(client.bytes, 204);
    const auto boundary = client.bytes.size();
    client.send(uploadRequest("GET", uploadPath));
    f.until([&] { return f.dispatcher.jobs.size() == 2; });
    auto job = f.job<GetUploadHistoryCommand, UploadHistoryView>(1);
    job->result.emplace(historyView());
    f.dispatcher.release(job);
    f.until([&] {client.read();return client.eof; });
    status(client.bytes.substr(boundary), 200);
    BOOST_CHECK_EQUAL(Json::parse(body(client.bytes.substr(boundary)))["id"], uploadId.toString());
}
// 准备失败须隔离未读正文，仅授权后的偏移冲突可公开当前位置。
BOOST_AUTO_TEST_CASE(prepareRejectionClosesUnconsumedBodyAndOffsetDetailsAreAuthorizedOnly) {
    UploadFixture f;
    auto input = patchRequest("abc", false) + uploadRequest("GET", uploadPath);
    auto conflict = PatchPreparation{ PatchOffsetConflict{ UploadOffset::from(17).value() } };
    auto wire = complete<PreparePatchCommand, PatchPreparation>(f, input, std::move(conflict));
    status(wire, 409);
    BOOST_CHECK_EQUAL(Json::parse(body(wire))["error"]["details"]["offset"], "17");
    BOOST_CHECK_EQUAL(f.dispatcher.jobs.size(), 1);
    wire = complete<PreparePatchCommand, PatchPreparation>(f, patchRequest("abc"), ErrorCode::UploadOffsetMismatch);
    status(wire, 409);
    BOOST_CHECK(Json::parse(body(wire))["error"]["details"].empty());
    f.dispatcher.rejection = SubmitError::QueueFull;
    status(f.exchange(patchRequest("abc")), 503);
}
// 块写入或确认被拒绝及异步失败都不能报告新偏移。
BOOST_AUTO_TEST_CASE(patchFeedAndFinishRejectionAndFailureNeverConfirmOffset) {
    for (int mode = 0; mode < 4; ++mode) {
        UploadFixture f;
        Client client(f.server.listenAddress());
        client.send(patchRequest("abc"));
        f.until([&] { return f.dispatcher.jobs.size() == 1; });
        auto gate = f.prepare();
        if (mode == 0) gate->feedRejection = SubmitError::QueueFull;
        if (mode == 1) gate->finishRejection = SubmitError::Stopping;
        if (mode != 0) {
            f.until([&] { return static_cast<bool>(gate->feedCallback); });
            gate->deliverFeed(mode == 2 ? std::optional<ErrorCode>(ErrorCode::StorageFull) : std::nullopt);
        }
        if (mode == 3) {
            f.until([&] { return static_cast<bool>(gate->finishCallback); });
            gate->deliverFinish(ErrorCode::CommitOutcomeUnknown);
        }
        f.until([&] {client.read();return client.eof; });
        status(client.bytes, mode == 3 ? 500 : 503);
        BOOST_CHECK(client.bytes.find("upload-offset:") == std::string::npos);
        BOOST_CHECK(gate->cancelled);
    }
}
// 分别在准备、写块和确认时超时，迟到完成不能再发送成功。
BOOST_AUTO_TEST_CASE(patchTimeoutAtPrepareFeedAndFinishConsumesLateResults) {
    for (int phase = 0; phase < 3; ++phase) {
        UploadFixture f({ 128, 15, 30, 0.04, 0.04 });
        Client client(f.server.listenAddress());
        client.send(patchRequest("abc"));
        f.until([&] { return f.dispatcher.jobs.size() == 1; });
        auto job = f.job<PreparePatchCommand, PatchPreparation>();
        job->running = true;
        std::shared_ptr<PatchGate> gate;
        if (phase) {
            gate = f.prepare();
            f.until([&] { return static_cast<bool>(gate->feedCallback); });
            if (phase == 2) {
                gate->deliverFeed();
                f.until([&] { return static_cast<bool>(gate->finishCallback); });
            }
        }
        f.until([&] {client.read();return client.eof; });
        const auto before = client.bytes;
        if (!phase)
            gate = f.prepare();
        else if (phase == 1)
            gate->deliverFeed();
        else
            gate->deliverFinish(UploadOffset::from(3).value());
        f.until([&] { return gate->destroyed && (!gate->task || gate->task->delivered); });
        client.read();
        BOOST_CHECK_EQUAL(client.bytes, before);
        BOOST_CHECK(client.bytes.find("204 No Content") == std::string::npos);
        BOOST_CHECK(gate->cancelled);
    }
}
// 逐阶段强停应取消流，宽限期仍允许已有 PATCH 完成。
BOOST_AUTO_TEST_CASE(forcedStopAtEveryPatchPhaseAndGraceAllowsExistingPatch) {
    for (int phase = 0; phase < 3; ++phase) {
        UploadFixture f;
        Client client(f.server.listenAddress());
        client.send(patchRequest("abc"));
        f.until([&] { return f.dispatcher.jobs.size() == 1; });
        f.job<PreparePatchCommand, PatchPreparation>()->running = true;
        std::shared_ptr<PatchGate> gate;
        if (phase) {
            gate = f.prepare();
            f.until([&] { return static_cast<bool>(gate->feedCallback); });
            if (phase == 2) {
                gate->deliverFeed();
                f.until([&] { return static_cast<bool>(gate->finishCallback); });
            }
        }
        f.server.stop(0, [&] { f.stopped = true; });
        f.until([&] {client.read();return f.stopped&&client.eof; });
        if (!phase)
            gate = f.prepare();
        else if (phase == 1)
            gate->deliverFeed();
        else
            gate->deliverFinish(UploadOffset::from(3).value());
        f.until([&] { return gate->destroyed && (!gate->task || gate->task->delivered); });
        BOOST_CHECK(gate->cancelled);
    }
    UploadFixture f;
    Client client(f.server.listenAddress());
    client.send(patchRequest("abc"));
    f.until([&] { return f.dispatcher.jobs.size() == 1; });
    auto gate = f.prepare();
    f.until([&] { return static_cast<bool>(gate->feedCallback); });
    f.ready = false;
    f.server.stop(0.5, [&] { f.stopped = true; });
    gate->deliverFeed();
    f.until([&] { return static_cast<bool>(gate->finishCallback); });
    gate->deliverFinish(UploadOffset::from(3).value());
    f.until([&] {client.read();return client.eof&&f.stopped; });
    status(client.bytes, 204);
}
// 控制请求的方法、媒体和条件不合法时不产生业务任务。
BOOST_AUTO_TEST_CASE(protocolRejectionsAndMethodsDoNotSubmit) {
    UploadFixture f;
    for (const auto& path :
         { std::string("/api/v1/uploads"), uploadPath, uploadPath + "/complete", std::string("/api/v1/admin/storage") })
        status(f.exchange(uploadRequest("OPTIONS", path)), 405);
    status(f.exchange(uploadRequest("GET", uploadPath, "x")), 413);
    status(f.exchange(uploadRequest("GET", "/api/v1/uploads?state=OPEN")), 400);
    status(f.exchange(uploadRequest("POST", "/api/v1/uploads", "{}", "Content-Type: application/json\r\n")), 400);
    status(f.exchange(uploadRequest("PUT", "/api/v1/admin/storage", "{}", "Content-Type: application/json\r\n")), 428);
    auto input = patchRequest("abc");
    const auto auth = input.find(uploadAuth);
    input.erase(auth, uploadAuth.size());
    status(f.exchange(input), 401);
    status(f.exchange(uploadRequest("PATCH", uploadPath, "abc", "Content-Type: application/offset+octet-stream\r\n")), 400);
    input = "PATCH " + uploadPath + " HTTP/1.1\r\nHost: localhost\r\n" + uploadAuth +
            "Upload-Offset: 0\r\nContent-Type: application/offset+octet-stream\r\n\r\n";
    status(f.exchange(input), 411);
    status(f.exchange(uploadRequest("PATCH", uploadPath, "abc", "Upload-Offset: 0\r\nContent-Type: multipart/form-data\r\n")), 415);
    BOOST_CHECK(f.dispatcher.jobs.empty());
}
// 即使客户端获准继续发送，准备操作仍可在未收正文时拒绝身份。
BOOST_AUTO_TEST_CASE(expectContinueIsNotAuthorizationAndPrepareCanRejectWithoutBody) {
    UploadFixture f;
    Client client(f.server.listenAddress());
    auto request = patchRequest("abc");
    request.insert(request.find("\r\n\r\n"), "\r\nExpect: 100-continue");
    client.send(request.substr(0, request.find("\r\n\r\n") + 4));
    f.until([&] {client.read();return f.dispatcher.jobs.size()==1 && client.bytes.find("100 Continue")!=std::string::npos; });
    auto job = f.job<PreparePatchCommand, PatchPreparation>();
    BOOST_CHECK(f.gates.empty());
    job->result.emplace(ErrorCode::Unauthenticated);
    f.dispatcher.release(job);
    f.until([&] {client.read();return client.eof; });
    BOOST_CHECK(client.bytes.find("401 Unauthorized") != std::string::npos);
    BOOST_CHECK(client.bytes.find("upload-offset:") == std::string::npos);
    BOOST_CHECK(client.bytes.find("test-token") == std::string::npos);
}
// 拒绝冲突的长度、超限正文和不合要求的来源或媒体头。
BOOST_AUTO_TEST_CASE(patchFramingLimitsAndSecurityRejectBeforeDispatch) {
    UploadFixture f;
    auto header = [&](std::string fields) {
        return "PATCH " + uploadPath + " HTTP/1.1\r\nHost: localhost\r\n" + uploadAuth + fields + "\r\n";
    };
    const std::string type = "Content-Type: application/offset+octet-stream\r\nUpload-Offset: 0\r\n";
    status(f.exchange(header(type + "Content-Length: 8388609\r\n")), 413);
    status(f.exchange(header(type + "Content-Length: 0\r\n")), 400);
    status(f.exchange(header(type + "Transfer-Encoding: chunked\r\n")), 415);
    status(f.exchange(header(type + "Transfer-Encoding: chunked\r\nContent-Length: 1\r\n")), 400);
    status(f.exchange(header(type + "Content-Length: 1\r\nContent-Length: 1\r\n")), 400);
    status(f.exchange(header(type + "Content-Length: 1\r\nTrailer: x\r\n")), 400);
    status(f.exchange(header(type + "Content-Length: 1\r\nUpload-Offset: 0\r\n")), 400);
    status(f.exchange(header(type + "Content-Length: 1\r\nCookie: __Host-anof_session=x\r\n")), 400);
    status(
        f.exchange(header(
            "Content-Type: application/offset+octet-stream; charset=utf-8\r\nUpload-Offset: 0\r\nContent-Length: 1\r\n")),
        415);
    status(f.exchange(header(type + "Content-Length: 1\r\nContent-Encoding: gzip\r\n")), 415);
    BOOST_CHECK(f.dispatcher.jobs.empty());
}
// 断连后交付在途结果，不得将其写入后续交换。
BOOST_AUTO_TEST_CASE(disconnectedPeerAndLateTasksRetireWithoutAnotherExchange) {
    for (int phase = 0; phase < 3; ++phase) {
        UploadFixture f({ 128, 15, 30, 0.04, 0.04 });
        Client client(f.server.listenAddress());
        client.send(patchRequest("abc"));
        f.until([&] { return f.dispatcher.jobs.size() == 1; });
        f.job<PreparePatchCommand, PatchPreparation>()->running = true;
        std::shared_ptr<PatchGate> gate;
        if (phase) {
            gate = f.prepare();
            f.until([&] { return static_cast<bool>(gate->feedCallback); });
            if (phase == 2) {
                gate->deliverFeed();
                f.until([&] { return static_cast<bool>(gate->finishCallback); });
            }
        }
        ::shutdown(client.fd, SHUT_RDWR);
        // 暂停读取时 FIN 未必立刻可见；保留有限 HTTP 期限作为兜底。
        f.until([&] { return f.finished == 1; });
        if (!phase)
            gate = f.prepare();
        else if (phase == 1)
            gate->deliverFeed();
        else
            gate->deliverFinish(ErrorCode::CommitOutcomeUnknown);
        f.until([&] { return gate->destroyed && (!gate->task || gate->task->delivered); });
        BOOST_CHECK(gate->cancelled);
        BOOST_CHECK_EQUAL(f.dispatcher.jobs.size(), 1);
        status(complete<GetUploadHistoryCommand, UploadHistoryView>(f, uploadRequest("GET", uploadPath), historyView()), 200);
    }
}
// HEAD 错误抑制正文，预算条件仍完整传给应用裁决。
BOOST_AUTO_TEST_CASE(controlErrorsHeadSuppressionAndStorageBindingPassThrough) {
    UploadFixture f;
    for (auto code : { ErrorCode::Unauthenticated, ErrorCode::Forbidden, ErrorCode::NotFound,
                       ErrorCode::PreconditionFailed, ErrorCode::UploadTerminated, ErrorCode::UserActiveUploadLimit,
                       ErrorCode::StorageFull, ErrorCode::CommitOutcomeUnknown }) {
        const auto getWire = complete<GetUploadHistoryCommand, UploadHistoryView>(f, uploadRequest("GET", uploadPath), code);
        const auto expected = errorResponse(protocolError(code), Identity{}.forExchange(1, 1));
        status(getWire, static_cast<int>(expected.headers.statusCode()));
        BOOST_CHECK(Json::parse(body(getWire))["error"]["code"] == Json::parse(expected.body)["error"]["code"]);
        const auto wire = complete<GetUploadCommand, UploadView>(f, uploadRequest("HEAD", uploadPath), code);
        status(wire, static_cast<int>(errorResponse(transferError(code), Identity{}.forExchange(1, 1)).headers.statusCode()));
        BOOST_CHECK(body(wire).empty());
        BOOST_CHECK(wire.find("Content-Length:") != std::string::npos);
        BOOST_CHECK(wire.find("upload-offset:") == std::string::npos);
        BOOST_CHECK(wire.find("etag:") == std::string::npos);
    }
    for (auto rejection : { SubmitError::QueueFull, SubmitError::Stopping, SubmitError::RateLimited }) {
        f.dispatcher.rejection = rejection;
        status(f.exchange(uploadRequest("GET", uploadPath)), rejection == SubmitError::RateLimited ? 429 : 503);
    }
    f.dispatcher.rejection.reset();
    const auto other = InstanceId::parse("70000000-0000-4000-8000-000000000002").value();
    auto input =
        uploadRequest("PUT", "/api/v1/admin/storage", "{\"content_budget_bytes\":\"0\"}",
                      "Content-Type: application/json\r\nIf-Match: \"storage-" + other.toString() + "-2\"\r\n");
    status(complete<SetStorageBudgetCommand, StorageView>(f, input, ErrorCode::PreconditionFailed), 412);
    auto job = f.job<SetStorageBudgetCommand, StorageView>(f.dispatcher.jobs.size() - 1);
    BOOST_CHECK(job->command.condition.instance == other);
    BOOST_CHECK_EQUAL(job->command.condition.revision.value(), 2);
}
// 关闭就绪门后拒绝新追加，保留宽限期内已接纳的准备任务。
BOOST_AUTO_TEST_CASE(newPatchRequiresReadyButAcceptedPreparationSurvivesGrace) {
    UploadFixture f;
    f.ready = false;
    status(f.exchange(patchRequest("abc")), 503);
    BOOST_CHECK(f.dispatcher.jobs.empty());
    f.ready = true;
    Client client(f.server.listenAddress());
    client.send(patchRequest("abc"));
    f.until([&] { return f.dispatcher.jobs.size() == 1; });
    f.ready = false;
    f.server.stop(0.5, [&] { f.stopped = true; });
    auto gate = f.prepare();
    f.until([&] { return static_cast<bool>(gate->feedCallback); });
    gate->deliverFeed();
    f.until([&] { return static_cast<bool>(gate->finishCallback); });
    gate->deliverFinish(UploadOffset::from(3).value());
    f.until([&] {client.read();return client.eof&&f.stopped; });
    status(client.bytes, 204);
}

// 仅允许单向隐藏历史，不能把隐藏解释为取消任务。
BOOST_AUTO_TEST_CASE(historyHideIsStrictAndDoesNotCancelUpload) {
    UploadFixture f;
    const auto path = uploadPath + "/history";
    for (auto invalid : { "{}", "{\"hidden\":false}", "{\"hidden\":true,\"hidden\":true}", "{\"hidden\":true,\"unknown\":1}" })
        status(f.exchange(uploadRequest("PUT", path, invalid, "Content-Type: application/json\r\n")), 400);
    status(f.exchange(uploadRequest("PUT", path, "{\"hidden\":true}", "Content-Type: application/json\r\nIf-Match: *\r\n")), 400);
    status(f.exchange(uploadRequest("PUT", path + "?limit=1", "{\"hidden\":true}", "Content-Type: application/json\r\n")), 400);
    BOOST_CHECK(f.dispatcher.jobs.empty());
    auto wire = complete<HideUploadHistoryCommand, UploadHistoryVisibility>(
        f, uploadRequest("PUT", path, "{\"hidden\":true}", "Content-Type: application/json\r\n"),
        UploadHistoryVisibility{ uploadId, UtcTime{} });
    status(wire, 200);
    auto json = Json::parse(body(wire));
    BOOST_CHECK_EQUAL(json.size(), 2);
    BOOST_CHECK_EQUAL(json["id"], uploadId.toString());
    BOOST_CHECK_EQUAL(json["hidden_at"], "1970-01-01T00:00:00.000000Z");
    BOOST_CHECK((f.job<HideUploadHistoryCommand, UploadHistoryVisibility>()->command.id == uploadId));
    for (auto entry :
         { std::pair{ ErrorCode::NotFound, 404 }, std::pair{ ErrorCode::UploadStateConflict, 409 },
           std::pair{ ErrorCode::CommitOutcomeUnknown, 500 }, std::pair{ ErrorCode::QueryLimitExceeded, 503 } }) {
        wire = complete<HideUploadHistoryCommand, UploadHistoryVisibility>(
            f, uploadRequest("PUT", path, "{\"hidden\":true}", "Content-Type: application/json\r\n"), entry.first);
        status(wire, entry.second);
    }
}
// 按创建键核对隐藏记录和普通列表应选择不同命令。
BOOST_AUTO_TEST_CASE(hiddenUploadLookupAndOrdinaryListUseDistinctCommands) {
    UploadFixture f;
    auto hidden = historyView();
    hidden.visibility.hiddenAt = UtcTime{};
    auto wire = complete<GetUploadHistoryCommand, UploadHistoryView>(f, uploadRequest("GET", uploadPath), hidden);
    status(wire, 200);
    BOOST_CHECK(Json::parse(body(wire))["history_hidden_at"].is_string());
    wire = complete<FindUploadHistoryCommand, UploadHistoryView>(
        f, uploadRequest("GET", "/api/v1/uploads?client_upload_id=" + operationId.toString()), hidden);
    status(wire, 200);
    BOOST_CHECK(Json::parse(body(wire))["items"][0]["history_hidden_at"].is_string());
    wire = complete<BrowseUploadsCommand, BrowseUploadPage>(
        f, uploadRequest("GET", "/api/v1/uploads?sort_by=name&sort_order=desc"), BrowseUploadPage{});
    status(wire, 200);
    BOOST_CHECK(Json::parse(body(wire))["items"].empty());
    auto job = f.job<BrowseUploadsCommand, BrowseUploadPage>(2);
    BOOST_CHECK(job->command.order.field == UploadSort::Name);
    BOOST_CHECK(job->command.order.direction == SortDirection::Descending);
    BOOST_CHECK_EQUAL(job->command.size.value(), 100);
}
// 隐藏请求的同步拒绝不等于已接纳任务超时，后者仍须交付。
BOOST_AUTO_TEST_CASE(historyHideQueueRejectionTimeoutAndLateCompletion) {
    UploadFixture f({ 128, 0.1, 0.03 });
    const auto input = uploadRequest("PUT", uploadPath + "/history", "{\"hidden\":true}", "Content-Type: application/json\r\n");
    f.dispatcher.rejection = SubmitError::QueueFull;
    status(f.exchange(input), 503);
    BOOST_CHECK(f.dispatcher.jobs.empty());
    f.dispatcher.rejection.reset();
    Client client(f.server.listenAddress());
    client.send(input);
    f.until([&] { return f.dispatcher.jobs.size() == 1; });
    auto job = f.job<HideUploadHistoryCommand, UploadHistoryVisibility>();
    job->running = true;
    f.until([&] {client.read();return client.eof; });
    const auto before = client.bytes;
    job->result.emplace(ErrorCode::CommitOutcomeUnknown);
    f.dispatcher.release(job);
    f.until([&] { return f.dispatcher.deliveries == 1; });
    client.read();
    BOOST_CHECK_EQUAL(client.bytes, before);
}
// 查询不合法或游标认证端口失败时都不应提交浏览任务。
BOOST_AUTO_TEST_CASE(browseRejectedQueriesAndSignerErrorsNeverDispatch) {
    UploadFixture f;
    const std::vector<std::string> paths{
        "/api/v1/nodes/" + uploadParent.toString() + "/children?",
        "/api/v1/search?space_id=" + uploadSpace.toString() + "&q=x&",
        "/api/v1/trash?space_id=" + uploadSpace.toString() + "&",
        "/api/v1/admin/users?", "/api/v1/admin/invites?", "/api/v1/uploads?"
    };
    for (const auto& path : paths)
        for (auto query : { "sort_by=path", "sort_order=asc&sort_order=desc", "limit=201", "cursor=bad", "unknown=x" })
            status(f.exchange(uploadRequest("GET", path + query)), 400);
    BOOST_CHECK(f.dispatcher.jobs.empty());
    const auto user = UserId::parse("40000000-0000-4000-8000-000000000001").value();
    auto cursor = listingCursor(user, ListingScope::Uploads, kUploadOrder, std::int64_t{ 0 }, uploadId);
    auto wire = encodeListingCursor(cursor, f.cursors);
    BOOST_REQUIRE(wire);
    f.cursors.error = ErrorCode::InternalError;
    status(f.exchange(uploadRequest("GET", "/api/v1/uploads?cursor=" + wire.value())), 500);
    BOOST_CHECK(f.dispatcher.jobs.empty());
}

// 改投和重放直接使用任务返回的展示数据，不追加查询。
BOOST_AUTO_TEST_CASE(uploadMutationPresentationUsesAuthoritativeResultWithoutRequery) {
    UploadFixture f;
    const auto original = uploadView().target;
    const auto targetParent = NodeId::parse("20000000-0000-4000-8000-000000000002").value();
    auto check = [&](const std::string& wire, const UploadView& value, bool unavailable, bool hidden) {
        auto json = Json::parse(body(wire));
        BOOST_CHECK_EQUAL(json["original_parent_id"], original.parentId.toString());
        BOOST_CHECK_EQUAL(json["original_name"], original.name);
        BOOST_CHECK_EQUAL(json["parent_id"], value.target.parentId.toString());
        BOOST_CHECK_EQUAL(json["name"], value.target.name);
        BOOST_CHECK_EQUAL(json["history_hidden_at"].is_string(), hidden);
        BOOST_CHECK_EQUAL(json["target_path"]["status"], unavailable ? "unavailable" : "available");
        if (unavailable)
            BOOST_CHECK(json["target_path"]["segments"].is_null());
        else
            BOOST_CHECK(json["target_path"]["segments"] == Json::array({ "moved ancestor", value.target.name }));
        for (auto key : { "generation", "cleanup_pending", "location", "pending_blob_id", "cancel_requested" })
            BOOST_CHECK(!json.contains(key));
    };
    std::size_t submitted = 0;
    for (auto disposition : { UploadCreateDisposition::Created, UploadCreateDisposition::Creating, UploadCreateDisposition::Existing }) {
        for (bool unavailable : { false, true }) {
            auto value = uploadView();
            value.target = { targetParent, "changed.txt" };
            value.presentation.targetPath =
                unavailable ? UploadTargetPath(TargetPathUnavailable{})
                            : UploadTargetPath(SpacePath::parse({ "moved ancestor", "changed.txt" }).value());
            const bool hidden = disposition == UploadCreateDisposition::Existing;
            if (hidden) {
                value.state = UploadState::Cancelled;
                value.terminalAt = UtcTime{};
                value.presentation.historyHiddenAt = UtcTime{};
            }
            auto wire = complete<CreateUploadCommand, UploadCreated>(
                f, uploadRequest("POST", "/api/v1/uploads", createUploadJson(), "Content-Type: application/json\r\n"),
                UploadCreated{ value, disposition });
            status(wire, disposition == UploadCreateDisposition::Created ? 201 : disposition == UploadCreateDisposition::Creating ? 202
                                                                                                                                  : 200);
            check(wire, value, unavailable, hidden);
            BOOST_CHECK_EQUAL(f.dispatcher.jobs.size(), ++submitted);
        }
    }
    for (auto disposition : { UploadCompleteDisposition::Accepted, UploadCompleteDisposition::Completed }) {
        auto value = uploadView();
        value.target = { targetParent, "changed.txt" };
        value.presentation.targetPath = SpacePath::parse({ "moved ancestor", "changed.txt" }).value();
        if (disposition == UploadCompleteDisposition::Completed) {
            value.state = UploadState::Completed;
            value.terminalAt = UtcTime{};
            value.resultNodeId = targetParent;
            value.actualSha256 = Sha256::parse(std::string(64, 'a')).value();
        }
        auto input = Json{ { "parent_id", targetParent.toString() }, { "name", "changed.txt" } }.dump();
        auto wire = complete<CompleteUploadCommand, UploadCompletionAccepted>(
            f, uploadRequest("POST", uploadPath + "/complete", input, "Content-Type: application/json\r\n"),
            UploadCompletionAccepted{ value, disposition });
        status(wire, disposition == UploadCompleteDisposition::Completed ? 200 : 202);
        check(wire, value, false, false);
        const auto job = f.job<CompleteUploadCommand, UploadCompletionAccepted>(submitted);
        BOOST_REQUIRE(job->command.target);
        BOOST_CHECK(job->command.target->parentId == targetParent);
        BOOST_CHECK_EQUAL(job->command.target->name, "changed.txt");
        BOOST_CHECK_EQUAL(f.dispatcher.jobs.size(), ++submitted);
    }
}
// 展示结果不确定时不能伪造成功或把提交未知降为普通重试。
BOOST_AUTO_TEST_CASE(uploadMutationPresentationFailurePreservesUnknownOutcome) {
    UploadFixture f;
    for (auto error : { ErrorCode::CommitOutcomeUnknown, ErrorCode::NameConflict, ErrorCode::Retryable }) {
        auto created = complete<CreateUploadCommand, UploadCreated>(
            f, uploadRequest("POST", "/api/v1/uploads", createUploadJson(), "Content-Type: application/json\r\n"),
            error);
        auto completed = complete<CompleteUploadCommand, UploadCompletionAccepted>(
            f, uploadRequest("POST", uploadPath + "/complete", "{}", "Content-Type: application/json\r\n"), error);
        for (const auto& wire : { created, completed }) {
            status(wire, error == ErrorCode::CommitOutcomeUnknown ? 500 : error == ErrorCode::NameConflict ? 409
                                                                                                           : 503);
            auto json = Json::parse(body(wire));
            BOOST_CHECK_EQUAL(json["error"]["code"], error == ErrorCode::CommitOutcomeUnknown ? "COMMIT_OUTCOME_UNKNOWN"
                                                     : error == ErrorCode::NameConflict       ? "NAME_CONFLICT"
                                                                                              : "TEMPORARILY_UNAVAILABLE");
            BOOST_CHECK(!json.contains("target_path"));
            BOOST_CHECK(wire.find("location:") == std::string::npos);
        }
    }
    BOOST_CHECK_EQUAL(f.dispatcher.jobs.size(), 6);
}

// 一条流等待速率额度期间，另一条流仍可按获准前缀写入。
BOOST_AUTO_TEST_CASE(ratePausedPatchDoesNotBlockAnotherBodyAndSettlesPartialFeeds) {
    UploadFixture f;
    Client slow(f.server.listenAddress()), other(f.server.listenAddress());
    slow.send(patchRequest("abcde"));
    f.until([&] { return f.dispatcher.jobs.size() == 1; });
    auto credit = std::make_shared<CreditGate>();
    credit->available = 0;
    auto slowGate = f.prepare(0, credit);
    f.until([&] { return bool(credit->wake); });
    auto second = patchRequest("xyz");
    auto otherId = uploadId.toString();
    otherId.back() = '9';
    second.replace(second.find(uploadId.toString()), otherId.size(), otherId);
    other.send(second);
    f.until([&] { return f.dispatcher.jobs.size() == 2; });
    auto fastGate = f.prepare(1);
    f.until([&] { return bool(fastGate->feedCallback); });
    fastGate->deliverFeed();
    f.until([&] { return bool(fastGate->finishCallback); });
    fastGate->deliverFinish(UploadOffset::from(3).value());
    f.until([&] {other.read();return other.eof; });
    status(other.bytes, 204);
    BOOST_CHECK_EQUAL(slowGate->bytes, 0u);
    credit->resume(2);
    for (auto expected : { "ab", "cd", "e" }) {
        f.until([&] { return bool(slowGate->feedCallback); });
        BOOST_CHECK_EQUAL(std::string(reinterpret_cast<const char*>(slowGate->buffer->bytes.data()), slowGate->buffer->size), expected);
        slowGate->deliverFeed();
    }
    f.until([&] { return bool(slowGate->finishCallback); });
    slowGate->deliverFinish(UploadOffset::from(5).value());
    f.until([&] {slow.read();return slow.eof; });
    status(slow.bytes, 204);
    BOOST_CHECK(slow.bytes.find("upload-offset: 5") != std::string::npos);
    BOOST_CHECK_EQUAL(credit->charged, 5u);
    BOOST_CHECK(credit->cancelled);
}
// 并发或容量拒绝不得推进偏移，后续请求仍可重新申请。
BOOST_AUTO_TEST_CASE(patchAdmissionErrorsKeepOffsetAndAllowLaterRequests) {
    UploadFixture f;
    for (auto [error, http, code] : { std::tuple{ ErrorCode::UploadConcurrencyLimitReached, 429, "UPLOAD_CONCURRENCY_LIMIT_REACHED" },
                                      { ErrorCode::Retryable, 503, "TEMPORARILY_UNAVAILABLE" },
                                      { ErrorCode::UploadBusy, 409, "UPLOAD_BUSY" } }) {
        auto wire = complete<PreparePatchCommand, PatchPreparation>(f, patchRequest("abc"), error);
        status(wire, http);
        BOOST_CHECK(Json::parse(body(wire))["error"]["code"] == code);
        BOOST_CHECK(wire.find("upload-offset:") == std::string::npos);
        auto head = complete<GetUploadCommand, UploadView>(f, uploadRequest("HEAD", uploadPath), uploadView());
        status(head, 200);
        BOOST_CHECK(head.find("upload-offset: 0") != std::string::npos);
    }
}
// 取消须撤销额度唤醒，块投递失败应退还未使用的授权。
BOOST_AUTO_TEST_CASE(patchCancelWhileWaitingForCreditAndFeedRejectionRefund) {
    for (bool reject : { false, true }) {
        UploadFixture f;
        Client client(f.server.listenAddress());
        client.send(patchRequest("abc"));
        f.until([&] { return f.dispatcher.jobs.size() == 1; });
        auto credit = std::make_shared<CreditGate>();
        credit->available = 0;
        auto gate = f.prepare(0, credit);
        f.until([&] { return bool(credit->wake); });
        if (reject) {
            gate->feedRejection = SubmitError::QueueFull;
            credit->resume(2);
        } else
            f.server.stop(0, [&] { f.stopped = true; });
        f.until([&] {client.read();return client.eof && gate->cancelled; });
        if (reject) status(client.bytes, 503);
        BOOST_CHECK(credit->cancelled && !credit->wake);
        BOOST_CHECK_EQUAL(credit->charged, 0u);
    }
}

// 分别模拟同名和创建键冲突，错误回执不能暗示已有新上传。
BOOST_AUTO_TEST_CASE(registrationConflictsNeverAdvertiseAnUpload) {
    UploadFixture f;
    for (auto [error, code] : { std::pair{ ErrorCode::NameConflict, "NAME_CONFLICT" },
                                { ErrorCode::UploadKeyConflict, "UPLOAD_KEY_CONFLICT" } }) {
        auto wire = complete<CreateUploadCommand, UploadCreated>(
            f, uploadRequest("POST", "/api/v1/uploads", createUploadJson(), "Content-Type: application/json\r\n"), error);
        status(wire, 409);
        const auto json = Json::parse(body(wire));
        BOOST_CHECK_EQUAL(json.size(), 1u);
        BOOST_CHECK(json.at("error").at("code") == code);
        BOOST_CHECK(json.at("error").at("details") == Json::object());
        BOOST_CHECK(wire.find("location:") == std::string::npos);
        BOOST_CHECK(wire.find("upload_id") == std::string::npos);
        BOOST_CHECK(wire.find("file.txt") == std::string::npos);
    }
}

// 逐层触发登记上限，详情只解释本次命中的限制。
BOOST_AUTO_TEST_CASE(registrationReportsOnlyTheLimitingLayer) {
    UploadFixture f;
    for (auto [error, reason] : { std::pair{ ErrorCode::UserActiveUploadLimit, "USER_ACTIVE" },
                                  { ErrorCode::InstanceActiveUploadLimit, "INSTANCE_ACTIVE" },
                                  { ErrorCode::UserUploadRecordLimit, "USER_RECORDS" },
                                  { ErrorCode::InstanceUploadRecordLimit, "INSTANCE_RECORDS" } }) {
        auto wire = complete<CreateUploadCommand, UploadCreated>(
            f, uploadRequest("POST", "/api/v1/uploads", createUploadJson(), "Content-Type: application/json\r\n"), error);
        status(wire, 429);
        const auto detail = Json::parse(body(wire))["error"];
        BOOST_CHECK(detail["code"] == "UPLOAD_LIMIT_REACHED");
        BOOST_CHECK(detail["details"] == (Json{ { "reason", reason } }));
    }
}

// 等待字节额度仍受绝对期限约束，超时后不得再唤醒。
BOOST_AUTO_TEST_CASE(patchDeadlineCancelsPendingAllowance) {
    UploadFixture f({ 128, 15, 30, 0.3, 1 });
    Client client(f.server.listenAddress());
    client.send(patchRequest("abc"));
    f.until([&] { return f.dispatcher.jobs.size() == 1; });
    auto credit = std::make_shared<CreditGate>();
    credit->available = 0;
    auto gate = f.prepare(0, credit);
    f.until([&] { return bool(credit->wake); });
    f.until([&] { client.read(); return client.eof && gate->cancelled; });
    BOOST_CHECK(credit->cancelled && !credit->wake);
    BOOST_CHECK_EQUAL(credit->charged, 0u);
    BOOST_CHECK(client.bytes.find("upload-offset:") == std::string::npos);
}
