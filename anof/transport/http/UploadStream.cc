#include <anof/transport/http/TransferResponse.h>
#include <anof/transport/http/UploadStream.h>
#include <muduox/net/EventLoop.h>

#include <algorithm>
#include <cstring>
namespace anof::http {
namespace {
using namespace muduox::net;
/// 在 writer 所属循环推进一次上传追加，从异步准备到最终偏移确认。
/// 交换回调持有状态。准备成功后按额度逐块移交缓冲，同一时刻只允许一个文件任务在途。
/// 输入结束且最后一块归还后才提交确认。取消后停止收体，迟到的准备结果仍须释放流和额度。
class PatchState : public std::enable_shared_from_this<PatchState> {
public:
    PatchState(UploadDispatcher& dispatcher, RequestContext context, PreparePatchCommand command,
               std::shared_ptr<HttpResponseWriter> writer)
        : dispatcher_(dispatcher),
          context_(context),
          command_(command),
          writer_(std::move(writer)),
          loop_(EventLoop::getEventLoopOfCurrentThread()) {}
    /// 安装持有当前状态的回调，并把准备操作推迟到循环下一次调度。
    HttpStreamCallbacks callbacks() {
        auto self = shared_from_this();
        loop_->queueInLoop([weak = weak_from_this()] { if (auto state = weak.lock()) state->prepare(); });
        return { [self](std::string_view bytes) { return self->body(bytes); },
                 [self](const HttpRequest& request) { self->complete(request); }, [self] { self->cancel(); } };
    }

private:
    /// 判断能否继续接收输入或启动首次响应。
    bool active() const { return !cancelled_ && !responded_ && writer_->active(); }
    /// 尝试取消排队任务并放弃本地句柄，完成名额由执行器归还。
    void retireTask() {
        if (task_) {
            task_->cancelBeforeStart();
            task_.reset();
        }
    }
    /// 停止消费，撤销唤醒并取消流，不删除上传记录。
    void cancel() {
        if (cancelled_) return;
        cancelled_ = true;
        retireTask();
        if (allowance_) {
            allowance_->cancel();
            allowance_.reset();
        }
        if (stream_) {
            stream_->cancel();
            stream_.reset();
        }
        buffer_.reset();
        writer_->setWritableCallback({});
        response_.body.clear();
    }
    /// 停止本次交换并阻止连接继续解析剩余正文。
    void abort() {
        cancel();
        writer_->abort();
    }
    /// 选定唯一回复后释放输入资源，保留小响应直到写完或取消。
    void send(JsonResponse value) {
        if (!active()) return;
        responded_ = true;
        retireTask();
        if (allowance_) {
            allowance_->cancel();
            allowance_.reset();
        }
        if (stream_) {
            stream_->cancel();
            stream_.reset();
        }
        buffer_.reset();
        response_ = std::move(value);
        writer_->setWritableCallback([weak = weak_from_this()] { if (auto state = weak.lock()) state->pump(); });
        pump();
    }
    /// 从上次阻塞的阶段继续发送，不重发已被接受的前缀。
    void pump() {
        // 错误响应完成后显式 abort 未消费的输入；abort 排空已提交输出再关闭连接。
        if (cancelled_ || !responded_ || !writer_->active()) return;
        using Status = HttpResponseWriter::Status;
        try {
            const auto accepted = [this](HttpResponseWriter::Result result) {
                if (result.status == Status::Success) return true;
                if (result.status != Status::WouldBlock) abort();
                return false;
            };
            if (!responseStarted_) {
                if (!accepted(writer_->start(response_.headers, response_.body.size()))) return;
                responseStarted_ = true;
            }
            while (responseOffset_ < response_.body.size()) {
                auto result = writer_->write(std::string_view(response_.body).substr(responseOffset_, HttpResponseWriter::kMaxWriteBytes));
                // 即使返回 WouldBlock 也可能已经接纳部分字节，先推进位置再等待。
                responseOffset_ += result.acceptedBytes;
                if (!accepted(result)) return;
            }
            if (!accepted(writer_->finish())) return;
            writer_->setWritableCallback({});
            response_.body.clear();
            if (!inputComplete_) abort();
        } catch (...) {
            abort();
        }
    }

    /// 以关闭连接的错误响应结束可能尚未收完的输入。
    void fail(ProtocolError error) {
        auto response = errorResponse(error, context_.requestId);
        // prepare/feed 拒绝时仍可能有未消费输入，不能复用连接。
        response.headers.setCloseConnection(true);
        send(std::move(response));
    }
    /// 登记唯一任务，拒绝时立即按提交错误回复。
    bool accepted(TaskSubmission value) {
        if (auto* task = std::get_if<AcceptedTask>(&value)) {
            if (!task->handle) {
                abort();
                return false;
            }
            if (!active()) {
                task->handle->cancelBeforeStart();
                return false;
            }
            task_ = std::move(task->handle);
            return true;
        }
        fail(protocolError(std::get<SubmitError>(value)));
        return false;
    }
    /// 核对完成 ID 后释放当前任务位置，迟到结果不能推进状态。
    bool begin(std::uint64_t id) {
        if (!active()) return false;
        if (!task_ || task_->id() != id) {
            abort();
            return false;
        }
        task_.reset();
        return true;
    }
    /// 异步取得流和额度，只有代次和偏移相符才能恢复收体。
    void prepare() {
        if (!active()) return;
        try {
            accepted(dispatcher_.submit(context_, command_, [weak = weak_from_this()](TaskCompletion<PatchPreparation> completed) {
                auto state = weak.lock();
                // 迟到的成功结果仍持有独占流和速率预算，交换消失也必须主动取消两者。
                if (!state || !state->begin(completed.taskId)) {
                    if (auto* result = std::get_if<Result<PatchPreparation>>(&completed.outcome); result && *result) {
                        if (auto* patch = std::get_if<PreparedPatch>(&result->value()); patch) {
                            if (patch->allowance) patch->allowance->cancel();
                            if (patch->stream) patch->stream->cancel();
                        }
                    }
                    return;
                }
                try {
                    auto* result = std::get_if<Result<PatchPreparation>>(&completed.outcome);
                    if (!result) {
                        state->fail(ProtocolError::TemporarilyUnavailable);
                        return;
                    }
                    if (!*result) {
                        state->fail(transferError(result->error().code));
                        return;
                    }
                    if (auto* conflict = std::get_if<PatchOffsetConflict>(&result->value())) {
                        auto response = patchConflictResponse(*conflict, state->context_.requestId);
                        response.headers.setCloseConnection(true);
                        state->send(std::move(response));
                        return;
                    }
                    auto patch = std::get<PreparedPatch>(std::move(*result).value());
                    if (!patch.stream || !patch.allowance || patch.offset != state->command_.offset ||
                        patch.stream->generation() != patch.generation) {
                        if (patch.allowance) patch.allowance->cancel();
                        if (patch.stream) patch.stream->cancel();
                        state->abort();
                        return;
                    }
                    state->stream_ = std::move(patch.stream);
                    state->allowance_ = std::move(patch.allowance);
                    state->buffer_ = std::make_unique<TransferBlock>();
                    state->writer_->resumeBody();
                } catch (...) {
                    state->abort();
                }
            }));
        } catch (...) {
            abort();
        }
    }
    /// 只返回已移交给 feed 的前缀长度，暂时无法消费时返回零。
    std::size_t body(std::string_view bytes) {
        if (!active() || waitingCredit_ || !stream_ || !buffer_ || task_ || inputComplete_) return 0;
        const auto remaining = static_cast<std::size_t>(command_.length.value()) - consumed_;
        const auto wanted = std::min({ bytes.size(), kTransferBlockBytes, remaining });
        if (!wanted) {
            if (!bytes.empty()) fail(ProtocolError::InvalidArgument);
            return 0;
        }
        try {
            const auto size = allowance_->acquire(wanted, [weak = weak_from_this()] {
                if (auto state = weak.lock(); state && state->active() && state->waitingCredit_) {
                    state->waitingCredit_ = false;
                    state->writer_->resumeBody();
                }
            });
            if (!size) {
                waitingCredit_ = true;
                return 0;
            }
            if (size > wanted) {
                abort();
                return 0;
            }
            // 只复制额度允许的前缀，返回后不再持有框架的输入视图。
            buffer_->size = size;
            std::memcpy(buffer_->bytes.data(), bytes.data(), size);
            auto* original = buffer_.get();
            auto submission = stream_->feed(buffer_, [weak = weak_from_this(), original](TaskCompletion<OwnedTransferBlock> completed) {
                auto state = weak.lock();
                if (!state || !state->begin(completed.taskId)) return;
                try {
                    auto* result = std::get_if<Result<OwnedTransferBlock>>(&completed.outcome);
                    if (!result) {
                        state->fail(ProtocolError::TemporarilyUnavailable);
                        return;
                    }
                    if (!*result) {
                        state->fail(transferError(result->error().code));
                        return;
                    }
                    auto buffer = std::move(*result).value();
                    if (!buffer || buffer.get() != original || buffer->size > kTransferBlockBytes) {
                        state->abort();
                        return;
                    }
                    buffer->size = 0;
                    state->buffer_ = std::move(buffer);
                    // 收体与磁盘完成谁最后到达，谁负责触发唯一的 finish。
                    if (state->inputComplete_)
                        state->finish();
                    else
                        state->writer_->resumeBody();
                } catch (...) {
                    state->abort();
                }
            });
            const bool admitted = std::holds_alternative<AcceptedTask>(submission);
            // 只结算获准移交的字节。
            // 此时尚不能把消费量当成持久偏移。
            allowance_->settle(admitted ? size : 0);
            if (admitted) {
                if (buffer_) {
                    abort();
                    return 0;
                }
                consumed_ += size;
                if (!accepted(std::move(submission))) return 0;
                return size;
            }
            // 拒绝不得夺走缓冲；本次输入尚未消费。
            if (!buffer_) {
                abort();
                return 0;
            }
            accepted(std::move(submission));
        } catch (...) {
            abort();
        }
        return 0;
    }
    /// 校验尾部和总长度，允许最后一次 feed 的回调晚于输入结束。
    void complete(const HttpRequest& request) {
        if (!active() || inputComplete_) return;
        inputComplete_ = true;
        try {
            if (!request.trailers().empty() || consumed_ != static_cast<std::size_t>(command_.length.value())) {
                fail(ProtocolError::InvalidArgument);
                return;
            }
            if (!task_) finish();
        } catch (...) {
            abort();
        }
    }
    /// 仅当收体和块写入都结束时提交一次偏移确认。
    void finish() {
        if (!active() || !stream_ || task_ || !inputComplete_ || finishing_) return;
        finishing_ = true;
        try {
            accepted(stream_->finish([weak = weak_from_this()](TaskCompletion<UploadOffset> completed) {
                auto state = weak.lock();
                if (!state || !state->begin(completed.taskId)) return;
                try {
                    auto* result = std::get_if<Result<UploadOffset>>(&completed.outcome);
                    if (!result) {
                        state->fail(ProtocolError::TemporarilyUnavailable);
                        return;
                    }
                    if (!*result) {
                        state->fail(transferError(result->error().code));
                        return;
                    }
                    const auto offset = result->value().value();
                    // 先比较再相减，避免用起点加长度推导未经确认的结束位置。
                    if (offset < state->command_.offset.value() ||
                        offset - state->command_.offset.value() != state->command_.length.value()) {
                        state->abort();
                        return;
                    }
                    state->send(patchResponse(result->value(), state->context_.requestId));
                } catch (...) {
                    state->abort();
                }
            }));
        } catch (...) {
            abort();
        }
    }
    UploadDispatcher& dispatcher_;
    RequestContext context_;
    PreparePatchCommand command_;
    std::shared_ptr<HttpResponseWriter> writer_;
    EventLoop* loop_;
    std::unique_ptr<PatchStream> stream_;
    std::unique_ptr<TransferByteAllowance> allowance_;
    bool waitingCredit_ = false;
    OwnedTransferBlock buffer_;
    std::unique_ptr<TaskHandle> task_;
    JsonResponse response_;
    std::size_t responseOffset_ = 0;
    bool responseStarted_ = false;
    std::size_t consumed_ = 0;
    bool inputComplete_ = false, finishing_ = false, cancelled_ = false, responded_ = false;
};
}  // namespace
HttpStreamCallback makeUploadPatchStream(UploadDispatcher& dispatcher, RequestContext context, PreparePatchCommand command) {
    return [&dispatcher, context, command](const auto&, const auto& writer) {
        return std::make_shared<PatchState>(dispatcher, context, command, writer)->callbacks();
    };
}
}  // namespace anof::http
