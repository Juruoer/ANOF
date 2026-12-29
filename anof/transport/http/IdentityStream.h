// 提供控制请求从同步解析、异步投递到响应转换的模板入口。

#pragma once

#include <anof/application/ports/IdentityDispatcher.h>
#include <anof/transport/http/IdentityRequest.h>
#include <anof/transport/http/internal/AsyncRequestState.h>

#include <type_traits>
#include <utility>

namespace anof {
struct VisitorContext;
}
namespace anof::http {
/// 为一次控制请求创建收体、投递和发送回调。
/// parser 接收同步借用正文，返回 Parsed<Command>；须按值捕获自有路由/来源值。
/// formatter 接收 Value&& 和 RequestId（void 仅 RequestId），返回 Result<JsonResponse>。
/// passResult 为 true 时 formatter 接收完整 Result<Value>，负责区分空查询与业务错误。
/// submit 可指定只接收上下文和完成回调的具名查询方法。
/// mapError 仅转换已接纳任务的业务错误；同步提交拒绝沿用公共映射。
/// 依赖和 ready 的引用资源须覆盖全部任务完成及 HTTP 清理；不依赖具体 executor。
/// 调度器须在接纳返回后回到所属循环通知一次，拒绝时不通知。
/// 取消不等待任务退出。
template <typename Command, typename Value, bool passResult = false, typename Context, typename Parser,
          typename Formatter, typename Dispatcher, typename Submit = std::nullptr_t>
muduox::net::HttpStreamCallback makeIdentityStream(Dispatcher& dispatcher, Context context, RequestBody bodyKind,
                                                   Parser parser, Formatter formatter, std::function<bool()> ready,
                                                   ProtocolError (*mapError)(ErrorCode) = protocolError,
                                                   std::function<void()> onCancel = {}, Submit submit = nullptr) {
    static_assert(std::is_same_v<Context, RequestId> || std::is_same_v<Context, RequestContext> ||
                  std::is_same_v<Context, VisitorContext>);
    if (!ready || !mapError)
        throw std::invalid_argument("Identity stream requires readiness callback and error mapper");
    const RequestId id = [&] {
        if constexpr (std::is_same_v<Context, RequestId>)
            return context;
        else if constexpr (std::is_same_v<Context, VisitorContext>)
            return context.request;
        else
            return context.requestId;
    }();
    return [&dispatcher, context, id, bodyKind, parser = std::move(parser), formatter = std::move(formatter),
            ready = std::move(ready), mapError, submit,
            onCancel](const muduox::net::HttpRequest&, const std::shared_ptr<muduox::net::HttpResponseWriter>& writer) {
        using State = internal::AsyncRequestState;
        auto requestState = std::make_shared<State>(id, bodyKind, writer, ready);
        requestState->onCancel = onCancel;
        return requestState->callbacks([&dispatcher, context, id, parser, formatter, mapError, submit](
                                           std::string_view body, std::weak_ptr<State> weak) -> State::Submission {
            auto command = parser(body);
            if (const auto* error = std::get_if<ProtocolError>(&command)) return *error;
            Completion<Value> completion = [weak, id, formatter, mapError](TaskCompletion<Value> completed) {
                const auto state = weak.lock();
                if (!state || !state->beginCompletion(completed.taskId)) return;
                try {
                    auto* result = std::get_if<Result<Value>>(&completed.outcome);
                    if (!result) {
                        state->fail(ProtocolError::TemporarilyUnavailable);
                        return;
                    }
                    if constexpr (passResult) {
                        state->respond(formatter(std::move(*result), id));
                    } else {
                        if (!*result) {
                            state->fail(mapError(result->error().code));
                            return;
                        }
                        if constexpr (std::is_void_v<Value>)
                            state->respond(formatter(id));
                        else
                            state->respond(formatter(std::move(*result).value(), id));
                    }
                } catch (...) {
                    // 此回调在框架调用栈之外；转换/响应异常必须显式终止交换。
                    state->abort();
                }
            };
            // 具名查询端口没有命令参数，仍复用同一接纳与取消流程。
            auto submission = [&] {
                if constexpr (std::is_same_v<Submit, std::nullptr_t>)
                    return dispatcher.submit(context, std::get<Command>(std::move(command)), std::move(completion));
                else
                    return (dispatcher.*submit)(context, std::move(completion));
            }();
            if (auto* accepted = std::get_if<AcceptedTask>(&submission)) return std::move(*accepted);
            return std::get<SubmitError>(submission);
        });
    };
}
}  // namespace anof::http
