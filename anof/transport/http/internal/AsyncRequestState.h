// 约定单次控制请求的状态转换与响应所有权。
// IdentityStream.h 绑定命令和结果类型，IdentityStream.cc 实现各操作共用的收体、投递和发送逻辑。

#pragma once

#include <anof/application/ports/TaskDispatcher.h>
#include <anof/transport/http/JsonResponse.h>
#include <anof/transport/http/internal/ExchangeBuffer.h>
#include <muduox/net/http/HttpResponseWriter.h>

namespace muduox::net {
class EventLoop;
class HttpStreamSender;
}  // namespace muduox::net
namespace anof::http {
/// 区分完全禁止正文的路由和有界 JSON 收体。
enum class RequestBody { None,
                         Json };
namespace internal {
/// 在 writer 所属循环中管理一次控制请求，从收体、投递到发送或取消。
/// 用共享所有权创建对象后调用 callbacks。交换回调持有状态，任务完成回调只保留弱引用。
/// 任务完成后须先通过 beginCompletion 才能转换结果。取消阻止后续响应，不等待在途工作退出。
class AsyncRequestState : public std::enable_shared_from_this<AsyncRequestState> {
public:
    /// 区分已接纳、调度拒绝和投递前协议错误。
    using Submission = std::variant<AcceptedTask, SubmitError, ProtocolError>;
    /// 解析完整正文并尝试提交业务命令，返回提交结果。
    /// 正文只在调用期间有效。接纳后须在所属循环延后通知一次，拒绝时不通知。
    using Operation = std::function<Submission(std::string_view, std::weak_ptr<AsyncRequestState>)>;
    /// 为一次交换分配固定容量的收体缓冲并保存就绪回调。须在 writer 所属循环构造。
    AsyncRequestState(RequestId id, RequestBody body, std::shared_ptr<muduox::net::HttpResponseWriter> writer, std::function<bool()> ready);
    /// 在共享所有权建立后安装一次收体、完成和取消回调。
    muduox::net::HttpStreamCallbacks callbacks(Operation operation);
    /// 可选的业务停止通知，取消时至多调用一次。
    std::function<void()> onCancel;
    /// 核对任务编号并取得一次性处理结果的资格。仅返回 true 时才可转换结果或发送凭据。
    bool beginCompletion(std::uint64_t taskId);
    /// 发送转换后的响应，转换失败统一作为内部错误。
    void respond(Result<JsonResponse> response);
    /// 生成协议错误，可要求关闭有未消费输入的连接。
    void fail(ProtocolError error, bool close = false);
    /// 取消本地状态并中止交换，不尝试追加错误正文。
    void abort();

private:
    /// 复制输入片段并返回框架可释放的字节数。超限时清理已复制的正文并结束收体。
    std::size_t body(std::string_view part);
    /// 核对尾部和就绪状态后最多调用一次投递操作。
    void complete(const muduox::net::HttpRequest& request);
    /// 清理本地缓冲，通知批次并尝试取消排队任务。
    void cancel();
    /// 将正文复制到可擦除缓冲，由发送器按背压拉取。
    void send(JsonResponse response);
    RequestId id_;
    RequestBody bodyKind_;
    std::shared_ptr<muduox::net::HttpResponseWriter> writer_;
    std::function<bool()> ready_;
    muduox::net::EventLoop* loop_;
    ExchangeBuffer body_;
    Operation operation_;
    std::unique_ptr<TaskHandle> task_;
    std::shared_ptr<ExchangeBuffer> response_;
    std::shared_ptr<muduox::net::HttpStreamSender> sender_;
    bool inputComplete_ = false;
    bool taskComplete_ = false;
    bool cancelled_ = false;
};
}  // namespace internal
}  // namespace anof::http
