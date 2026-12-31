#include <anof/transport/http/AccountRequest.h>
#include <anof/transport/http/DriveRequest.h>
#include <anof/transport/http/IdentityStream.h>
#include <anof/transport/http/RequestCredentials.h>
#include <anof/transport/http/internal/AccountDeletionHandler.h>
#include <anof/transport/http/internal/BatchHandler.h>
#include <anof/transport/http/internal/FlatJson.h>
#include <anof/transport/http/internal/JsonOutput.h>

namespace anof::http::internal {
namespace {
using namespace muduox::net;
using Json = nlohmann::json;

/// 按正文顺序提取批次目标和可选的附加字段，依据 Item 类型解析逐项目标条件。
/// 每次解析使用独立对象，只允许根对象、items 数组及其成员对象。
/// 字段名借用至解析结束，析构时清理附加字段中的密码。
template <class Item>
class BatchInput final : public nlohmann::json_sax<Json> {
    static constexpr bool idOnly = std::is_same_v<Item, InviteTarget> || std::is_same_v<Item, ShareTarget> ||
                                   std::is_same_v<Item, SharedNodeTarget>;

public:
    BatchInput(std::string_view idKey, std::string_view extraKey) : idKey_(idKey), extraKey_(extraKey) {}
    ~BatchInput() override { clearText(extra); }
    std::string extra;
    std::vector<Item> items;
    bool start_object(std::size_t) override {
        if (level_ == 0) {
            level_ = 1;
            return true;
        }
        if (level_ != 2 || items.size() == kBatchItemLimit) return false;
        level_ = 3;
        return true;
    }
    bool end_object() override {
        // 在单项结束时构造类型化目标，以免下一项继承未填写的条件。
        if (level_ == 1) return haveItems_ && (extraKey_.empty() || haveExtra_) && key_.empty();
        if (level_ != 3 || !id_ || !key_.empty()) return false;
        using Id = decltype(Item::id);
        auto id = Id::parse(*id_);
        if (!id) return false;
        if constexpr (idOnly) {
            if constexpr (std::is_same_v<Item, SharedNodeTarget>) {
                if (id.value().toString() != *id_) return false;
            }
            items.push_back({ id.value() });
        } else {
            if (!tag_) return false;
            auto condition = [&] {
                if constexpr (std::is_same_v<Id, UserId>)
                    return parseAccountTag(*tag_);
                else
                    return parseDriveTag(*tag_);
            }();
            if (std::holds_alternative<ProtocolError>(condition)) return false;
            items.push_back({ id.value(), std::get<decltype(Item::expected)>(std::move(condition)) });
        }
        id_.reset();
        tag_.reset();
        level_ = 2;
        return true;
    }
    bool key(string_t& name) override {
        if (level_ == 1 && name == "items" && !haveItems_)
            key_ = "items";
        else if (level_ == 1 && !extraKey_.empty() && name == extraKey_ && !haveExtra_)
            key_ = extraKey_;
        else if (level_ == 3 && name == idKey_ && !id_)
            key_ = idKey_;
        else if (level_ == 3 && name == "if_match" && !idOnly && !tag_)
            key_ = "if_match";
        else
            return false;
        return true;
    }
    bool string(string_t& value) override {
        if (level_ == 1 && !extraKey_.empty() && key_ == extraKey_) {
            extra.swap(value);
            haveExtra_ = true;
        } else if (level_ == 3 && key_ == idKey_)
            id_ = std::move(value);
        else if (level_ == 3 && key_ == "if_match")
            tag_ = std::move(value);
        else
            return false;
        key_ = {};
        return true;
    }
    bool start_array(std::size_t) override {
        if (level_ != 1 || key_ != "items") return false;
        key_ = {};
        haveItems_ = true;
        level_ = 2;
        return true;
    }
    bool end_array() override {
        if (level_ != 2 || items.empty()) return false;
        level_ = 1;
        return true;
    }
    bool null() override { return false; }
    bool boolean(bool) override { return false; }
    bool number_integer(number_integer_t) override { return false; }
    bool number_unsigned(number_unsigned_t) override { return false; }
    bool number_float(number_float_t, const string_t&) override { return false; }
    bool binary(binary_t&) override { return false; }
    bool parse_error(std::size_t, const std::string&, const nlohmann::detail::exception&) override { return false; }

private:
    std::string_view idKey_, extraKey_, key_;
    std::optional<std::string> id_, tag_;
    int level_ = 0;
    bool haveItems_ = false, haveExtra_ = false;
};
/// 将批次停止原因映射为未执行项的公开错误码，不用于已执行但未获确认的项。
const char* stopCode(BatchStop reason) {
    switch (reason) {
    case BatchStop::AuthorizationChanged:
        return "AUTHORIZATION_CHANGED";
    case BatchStop::BudgetExceeded:
        return "BUDGET_EXCEEDED";
    case BatchStop::ServiceUnavailable:
        return "SERVICE_UNAVAILABLE";
    case BatchStop::CommitUnknown:
        return "COMMIT_OUTCOME_UNKNOWN";
    }
    throw std::logic_error("Invalid batch stop reason");
}
/// 编码批次中每个目标的结果，要求返回项与原目标顺序一一对应。
template <class Id, class Success>
Result<JsonResponse> batchResponse(const BatchReply<Id, Success>& reply, const std::vector<Id>& ids,
                                   RequestId request) {
    if (reply.size() != ids.size() || ids.empty() || ids.size() > kBatchItemLimit) return ErrorCode::InternalError;
    Json items = Json::array();
    for (std::size_t i = 0; i < reply.size(); ++i) {
        const auto& item = reply[i];
        if (item.id != ids[i]) return ErrorCode::InternalError;
        Json row{ { "id", item.id.toString() } };
        if (auto error = std::get_if<BatchRejected>(&item.outcome)) {
            row["outcome"] = "REJECTED";
            row["code"] = wireErrorCode(error->code == ErrorCode::IntegrityError ? ProtocolError::IntegrityError
                                                                                 : protocolError(error->code));
        } else if (auto stopped = std::get_if<BatchUnexecuted>(&item.outcome)) {
            row["outcome"] = "NOT_EXECUTED";
            row["code"] = stopCode(stopped->reason);
        } else if (std::holds_alternative<BatchCommitUnknown>(item.outcome)) {
            // 该项可能已经生效，客户端不能把它与尚未执行的后续项一起重试。
            row["outcome"] = "UNKNOWN";
            row["code"] = "COMMIT_OUTCOME_UNKNOWN";
        } else {
            row["outcome"] = "SUCCEEDED";
            if constexpr (std::is_same_v<Success, AccountDeletionStatus>) {
                const auto& task = std::get<Success>(item.outcome);
                if (task.userId != item.id) return ErrorCode::InternalError;
                auto json = deletionStatusJson(task, true);
                if (!json) return json.error();
                row["task"] = std::move(json).value();
            } else if constexpr (std::is_same_v<Success, TrashId>)
                row["trash_id"] = std::get<Success>(item.outcome).toString();
            else if constexpr (std::is_same_v<Success, NodeId>)
                row[std::is_same_v<Id, NodeId> ? "result_node_id" : "node_id"] =
                    std::get<Success>(item.outcome).toString();
        }
        items.push_back(std::move(row));
    }
    return jsonResponse(200, "OK", request, { { "items", std::move(items) } });
}
/// 创建批量写请求的收体、提交和响应回调，整个批次共享停止信号。
/// 字段名须在异步收体阶段持续有效。
template <class Command, class Success = std::monostate, class Dispatcher>
HttpRequestDecision batchWrite(Dispatcher& dispatcher, RequestContext ctx, AuthenticationSource source,
                               const std::function<bool()>& ready, std::string_view idKey,
                               std::string_view extraKey = {}, ShareBatch::Action action = ShareBatch::Action::Revoke) {
    using Targets = decltype(Command::targets);
    using Item = typename std::decay_t<decltype(std::declval<Targets>().items())>::value_type;
    using Id = decltype(Item::id);
    BatchStopSignal stop;
    auto ids = std::make_shared<std::vector<Id>>();
    // 路由传入的字段名来自字符串字面量，按值捕获的视图在收体期间仍然有效。
    auto parse = [=](std::string_view body) -> Parsed<Command> {
        BatchInput<Item> input(idKey, extraKey);
        if (body.find('\0') != std::string_view::npos || !Json::sax_parse(body, &input))
            return ProtocolError::InvalidArgument;
        // 先规范化各标识再检查集合约束，避免大小写不同的重复目标。
        auto targets = Targets::from(std::move(input.items));
        if (!targets) return ProtocolError::InvalidArgument;
        // 只保留核对回执所需的 ID，原命令及密码可随任务释放。
        for (const auto& target : targets.value().items()) ids->push_back(target.id);
        if constexpr (std::is_same_v<Command, ShareBatch>)
            return Command{ action, std::move(targets).value(), stop };
        else if constexpr (std::is_same_v<Command, DeleteUsersBatch>) {
            auto password = PasswordInput::parse(input.extra);
            if (!password) return ProtocolError::InvalidArgument;
            return Command{ std::move(targets).value(), std::move(password).value(), source, stop };
        } else if constexpr (std::is_same_v<Command, MoveNodesBatch>) {
            auto parent = NodeId::parse(input.extra);
            if (!parent) return ProtocolError::InvalidArgument;
            return Command{ parent.value(), std::move(targets).value(), stop };
        } else
            return Command{ std::move(targets).value(), stop };
    };
    // 停止信号供已经运行的批次在项间检查，取消排队任务无法替代它。
    return HttpRequestDecision::streaming(makeIdentityStream<Command, BatchReply<Id, Success>>(
        dispatcher, ctx, RequestBody::Json, parse,
        [ids](const auto& reply, RequestId request) { return batchResponse(reply, *ids, request); }, ready,
        protocolError, [stop] { stop.requestStop(); }));
}

/// 核对注销列表结果和请求范围后生成可继续查询的页面。
Result<JsonResponse> listResponse(const BoundDeletionPage& page, const ListDeletions& command,
                                  const CursorAuthenticator& auth, RequestId id) {
    if (page.items.size() > static_cast<std::size_t>(command.size.value())) return ErrorCode::InternalError;
    Json items = Json::array(), cursor = nullptr;
    for (const auto& item : page.items) {
        auto row = deletionStatusJson(item.status, false);
        if (!row || (item.loginName && std::holds_alternative<CompletedDeletion>(item.status.progress)))
            return ErrorCode::InternalError;
        row.value()["login_name"] = item.loginName ? Json(item.loginName->value()) : Json(nullptr);
        items.push_back(std::move(row).value());
    }
    if (page.next) {
        if (page.items.empty() || page.next->size != command.size || page.next->state != command.state)
            return ErrorCode::InternalError;
        const auto& last = page.items.back().status;
        if (last.userId != page.next->position.userId || last.acceptedAt != page.next->position.acceptedAt)
            return ErrorCode::InternalError;
        auto token = encodeDeletionCursor(*page.next, auth);
        if (!token) return token.error();
        cursor = token.value();
    }
    return jsonResponse(200, "OK", id, { { "items", std::move(items) }, { "next_cursor", std::move(cursor) } },
                        128 * 1024);
}
}  // namespace
HttpRequestDecision saveDecision(ShareActionDispatcher& actions, RequestContext ctx, ShareAccess access,
                                 const std::function<bool()>& ready) {
    BatchStopSignal stop;
    auto ids = std::make_shared<std::vector<NodeId>>();
    // 只移动一次短期凭据。流回调需要可复制，解析完毕后命令持有令牌。
    auto source = std::make_shared<ShareAccess>(std::move(access));
    auto parse = [source, ids, stop](std::string_view body) -> Parsed<SaveSharedNodes> {
        BatchInput<SharedNodeTarget> input("node_id", "parent_id");
        if (body.find('\0') != std::string_view::npos || !Json::sax_parse(body, &input))
            return ProtocolError::InvalidArgument;
        auto parent = NodeId::parse(input.extra);
        auto targets = BatchItems<SharedNodeTarget>::from(std::move(input.items));
        if (!parent || parent.value().toString() != input.extra || !targets) return ProtocolError::InvalidArgument;
        for (const auto& target : targets.value().items()) ids->push_back(target.id);
        return SaveSharedNodes{ std::move(*source), parent.value(), std::move(targets).value(), stop };
    };
    return HttpRequestDecision::streaming(makeIdentityStream<SaveSharedNodes, SaveSharedNodesReply>(
        actions, ctx, RequestBody::Json, parse,
        [ids](const auto& reply, RequestId id) { return batchResponse(reply, *ids, id); }, ready,
        [](ErrorCode code) {
            return code == ErrorCode::IntegrityError ? ProtocolError::IntegrityError : protocolError(code);
        },
        [stop] { stop.requestStop(); }));
}

std::optional<muduox::net::HttpRequestDecision> batchDecision(
    const HttpRequest& head, std::string_view pattern, RequestContext ctx, AuthenticationSource source,
    ManagementBatchDispatcher& management, DriveBatchDispatcher& drive, HistoryDeletionDispatcher& deletion,
    ShareDispatcher& shares, const CursorAuthenticator& auth, const std::function<bool()>& ready) {
    auto reject = [&](ProtocolError e) {
        return HttpRequestDecision::respond(errorResponse(e, ctx.requestId).buffered(true));
    };
    if (pattern == "/api/v1/admin/user-deletions") {
        if (auto e = validateBodylessHeaders(head.headers())) return reject(*e);
        auto parsed = parseDeletionList(head.query(), auth);
        if (!parsed) return reject(protocolError(parsed.error().code));
        auto command = std::move(parsed).value();
        return HttpRequestDecision::streaming(makeIdentityStream<ListDeletions, BoundDeletionPage>(
            management, ctx, RequestBody::None, [command](auto) -> Parsed<ListDeletions> { return command; },
            [command, &auth](const auto& page, RequestId id) { return listResponse(page, command, auth, id); }, ready));
    }
    if (pattern.find("/batch") == std::string_view::npos) return {};
    if (auto e = validateNoQuery(head.query())) return reject(*e);
    if (head.headers().getSingle("If-Match").status != HttpHeaders::SingleStatus::Missing)
        return reject(ProtocolError::InvalidArgument);
    if (auto e = validateJsonContentHeaders(head.headers())) return reject(*e);
    if (pattern == "/api/v1/admin/user-deletions/batch")
        return batchWrite<DeleteUsersBatch, AccountDeletionStatus>(management, ctx, source, ready, "user_id",
                                                                   "current_password");
    if (pattern == "/api/v1/admin/users/batch/disable")
        return batchWrite<DisableUsersBatch>(management, ctx, source, ready, "user_id");
    if (pattern == "/api/v1/shares/batch/delete" || pattern == "/api/v1/shares/batch/revoke")
        return batchWrite<ShareBatch>(
            shares, ctx, source, ready, "share_id", {},
            pattern == "/api/v1/shares/batch/delete" ? ShareBatch::Action::Delete : ShareBatch::Action::Revoke);
    if (pattern == "/api/v1/admin/invites/batch/delete")
        return batchWrite<DeleteInvitesBatch>(deletion, ctx, source, ready, "invite_id");
    if (pattern == "/api/v1/admin/invites/batch/revoke")
        return batchWrite<RevokeInvitesBatch>(management, ctx, source, ready, "invite_id");
    if (pattern == "/api/v1/nodes/batch/move")
        return batchWrite<MoveNodesBatch>(drive, ctx, source, ready, "node_id", "parent_id");
    if (pattern == "/api/v1/nodes/batch/trash")
        return batchWrite<TrashNodesBatch, TrashId>(drive, ctx, source, ready, "node_id");
    if (pattern == "/api/v1/trash/batch/restore")
        return batchWrite<RestoreTrashBatch, NodeId>(drive, ctx, source, ready, "trash_id");
    if (pattern == "/api/v1/trash/batch/purge")
        return batchWrite<PurgeTrashBatch>(drive, ctx, source, ready, "trash_id");
    return {};
}
}  // namespace anof::http::internal
