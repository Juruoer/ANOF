#include <anof/transport/http/DownloadStream.h>
#include <anof/transport/http/TransferResponse.h>
#include <anof/transport/http/internal/DownloadState.h>

#include <algorithm>
namespace anof::http::internal {
using namespace muduox::net;
DownloadState::DownloadState(TransferDispatcher& dispatcher, RequestContext context, OpenDownloadCommand command,
                             HttpHeaders conditions, std::function<bool()> ready,
                             std::shared_ptr<HttpResponseWriter> writer)
    : DownloadState(
          [&dispatcher, context, command](auto cb) { return dispatcher.submit(context, command, std::move(cb)); },
          context.requestId, command, std::move(conditions), std::move(ready), std::move(writer), {}) {}
DownloadState::DownloadState(std::function<TaskSubmission(Completion<OpenedDownload>)> submit, RequestId request,
                             OpenDownloadCommand command, HttpHeaders conditions, std::function<bool()> ready,
                             std::shared_ptr<HttpResponseWriter> writer, std::function<void()> startedBody)
    : submit_(std::move(submit)),
      request_(request),
      startedBody_(std::move(startedBody)),
      command_(command),
      conditions_(std::move(conditions)),
      ready_(std::move(ready)),
      writer_(std::move(writer)) {}
HttpStreamCallbacks DownloadState::callbacks() {
    auto self = shared_from_this();
    return { [self](std::string_view bytes) {
                if (!bytes.empty()) self->abort();
                return bytes.size();
            },
             [self](const HttpRequest& request) { self->complete(request); }, [self] { self->abort(); } };
}
void DownloadState::releaseStream() {
    if (allowance_) {
        allowance_->cancel();
        allowance_.reset();
    }
    // 先移走成员引用再注销回调，重入时不会重复取消同一条流。
    auto stream = std::move(stream_);
    if (!stream) return;
    try {
        stream->setCancellationCallback({});
    } catch (...) { /* cancel 仍须发生。 */
    }
    stream->cancel();
}
void DownloadState::cleanup() {
    if (task_) {
        task_->cancelBeforeStart();
        task_.reset();
    }
    releaseStream();
    buffer_.reset();
    errorBody_.clear();
    writer_->setWritableCallback({});
    waiting_ = Wait::None;
}
void DownloadState::abort() {
    // write 借用当前块。同步取消须等到 writer 返回并结算实收字节。
    if (writingContent_) {
        abortAfterWrite_ = true;
        return;
    }
    if (terminal_) return;
    terminal_ = true;
    cleanup();
    writer_->abort();
}
bool DownloadState::begin(std::uint64_t id) {
    if (terminal_ || !writer_->active()) return false;
    if (!task_ || task_->id() != id) {
        abort();
        return false;
    }
    task_.reset();
    return true;
}
bool DownloadState::accept(TaskSubmission submission) {
    if (auto* accepted = std::get_if<AcceptedTask>(&submission)) {
        if (!accepted->handle) {
            abort();
            return false;
        }
        if (terminal_) {
            accepted->handle->cancelBeforeStart();
            return false;
        }
        task_ = std::move(accepted->handle);
        return true;
    }
    fail(protocolError(std::get<SubmitError>(submission)));
    return false;
}
void DownloadState::complete(const HttpRequest& request) {
    if (terminal_ || inputComplete_) return;
    inputComplete_ = true;
    try {
        if (!request.trailers().empty()) {
            fail(ProtocolError::InvalidArgument);
            return;
        }
        if (!ready_()) {
            fail(ProtocolError::TemporarilyUnavailable);
            return;
        }
        accept(submit_([weak = weak_from_this()](TaskCompletion<OpenedDownload> result) {
            if (auto state = weak.lock()) state->open(std::move(result));
            // 交换已销毁也可能收到成功打开的流，此时没有后续状态负责清理。
            else if (auto* value = std::get_if<Result<OpenedDownload>>(&result.outcome); value && *value) {
                if (value->value().allowance) value->value().allowance->cancel();
                if (value->value().stream) value->value().stream->cancel();
            }
        }));
    } catch (...) {
        abort();
    }
}
void DownloadState::open(TaskCompletion<OpenedDownload> completed) {
    if (!begin(completed.taskId)) {
        if (auto* value = std::get_if<Result<OpenedDownload>>(&completed.outcome); value && *value) {
            if (value->value().allowance) value->value().allowance->cancel();
            if (value->value().stream) value->value().stream->cancel();
        }
        return;
    }
    try {
        auto* result = std::get_if<Result<OpenedDownload>>(&completed.outcome);
        if (!result) {
            fail(ProtocolError::TemporarilyUnavailable);
            return;
        }
        if (!*result) {
            const auto code = result->error().code;
            fail(code == ErrorCode::IntegrityError ? ProtocolError::IntegrityError : transferError(code));
            return;
        }
        auto opened = std::move(*result).value();
        stream_ = std::move(opened.stream);
        allowance_ = std::move(opened.allowance);
        // 不支持的预览已经完成清理，即使 GET 也没有流。禁止将目的不符的回执降级成附件。
        const bool preview = command_.purpose == ContentPurpose::Preview;
        const auto* type = std::get_if<PreviewType>(&opened.presentation);
        const bool attachment = std::holds_alternative<Attachment>(opened.presentation);
        if (opened.descriptor.nodeId != command_.id || (preview ? attachment : !attachment)) {
            fail(ProtocolError::InternalError);
            return;
        }
        if (std::holds_alternative<PreviewUnsupported>(opened.presentation)) {
            fail(stream_ || allowance_ ? ProtocolError::InternalError : ProtocolError::PreviewUnsupported);
            return;
        }
        if (command_.metadataOnly == static_cast<bool>(allowance_) || command_.metadataOnly == static_cast<bool>(stream_)) {
            fail(ProtocolError::InternalError);
            return;
        }
        // 注册取消通知本身就可能同步触发中止，局部引用保护调用期间的流。
        if (auto stream = stream_) {
            stream->setCancellationCallback([weak = weak_from_this()] {
                if (auto state = weak.lock()) state->abort();
            });
            if (terminal_) return;
        }
        auto plan = downloadResponse(opened.descriptor, conditions_, command_.metadataOnly, request_, type ? std::optional{ *type } : std::nullopt);
        conditions_.clear();
        if (!plan) {
            fail(transferError(plan.error().code));
            return;
        }
        response_ = std::move(plan).value();
        responding_ = true;
        // 条件响应或空内容不再读取，即使 GET 已获准打开也要释放资格。
        if (!response_.content) releaseStream();
        writer_->setWritableCallback([weak = weak_from_this()] {
            if (auto state = weak.lock(); state && state->waiting_ != Wait::None) {
                state->waiting_ = Wait::None;
                state->pump();
            }
        });
        pump();
    } catch (...) {
        abort();
    }
}
void DownloadState::fail(ProtocolError error) {
    if (terminal_) return;
    // 已选定响应后不能用 JSON 替换正在发送的文件。
    if (started_ || responding_) {
        abort();
        return;
    }
    releaseStream();
    auto value = errorResponse(error, request_);
    response_.headers = std::move(value.headers);
    response_.length = value.body.size();
    response_.content = false;
    errorBody_ = std::move(value.body);
    responding_ = true;
    writer_->setWritableCallback([weak = weak_from_this()] {
        if (auto state = weak.lock(); state && state->waiting_ != Wait::None) {
            state->waiting_ = Wait::None;
            state->pump();
        }
    });
    pump();
}
bool DownloadState::handle(HttpResponseWriter::Result result, Wait stage) {
    if (terminal_) return false;
    if (result.status == HttpResponseWriter::Status::Success) return true;
    if (result.status == HttpResponseWriter::Status::WouldBlock)
        waiting_ = stage;
    else
        abort();
    return false;
}
void DownloadState::pump() {
    if (terminal_ || !responding_ || waiting_ != Wait::None || !writer_->active()) return;
    try {
        if (!started_) {
            if (!handle(writer_->start(response_.headers, response_.length), Wait::Start)) return;
            started_ = true;
        }
        if (response_.content) {
            if (task_ || waitingCredit_) return;
            while (buffer_ && buffer_->size > blockOffset_) {
                // consumed 可能同步取消并清空成员，局部引用要覆盖整次结算。
                const auto stream = stream_;
                const auto remaining = buffer_->size - blockOffset_;
                const auto grant = allowance_->acquire(remaining, [weak = weak_from_this()] {
                    if (auto state = weak.lock(); state && state->waitingCredit_ && !state->terminal_) {
                        state->waitingCredit_ = false;
                        state->pump();
                    }
                });
                if (!grant) {
                    waitingCredit_ = true;
                    return;
                }
                if (grant > remaining) {
                    abort();
                    return;
                }
                // write 借用当前块，重入的取消只能标记，不能在返回前释放缓冲。
                writingContent_ = true;
                const auto result = writer_->write(
                    std::string_view(reinterpret_cast<const char*>(buffer_->bytes.data()) + blockOffset_, grant));
                writingContent_ = false;
                // 先结算短写的实际字节，再处理取消或阻塞，已写前缀不会重复计费。
                allowance_->settle(result.acceptedBytes);
                blockOffset_ += result.acceptedBytes;
                sent_ += result.acceptedBytes;
                if (result.acceptedBytes) {
                    // 即使短写后同步取消，已接收的首段正文也只能通知一次。
                    if (startedBody_) std::exchange(startedBody_, {})();
                    stream->consumed(result.acceptedBytes);
                }
                if (abortAfterWrite_) {
                    abort();
                    return;
                }
                if (!handle(result, Wait::Write)) return;
                if (!result.acceptedBytes) {
                    abort();
                    return;
                }
                if (blockOffset_ != buffer_->size) continue;
                buffer_->size = 0;
                blockOffset_ = 0;
            }
            if (sent_ < *response_.length) {
                pull();
                return;
            }
        } else if (!command_.metadataOnly && sent_ < errorBody_.size()) {
            const auto result =
                writer_->write(std::string_view(errorBody_).substr(sent_, HttpResponseWriter::kMaxWriteBytes));
            sent_ += result.acceptedBytes;
            if (!handle(result, Wait::Write)) return;
            if (sent_ < errorBody_.size()) {
                pump();
                return;
            }
        }
        if (!handle(writer_->finish(), Wait::Finish)) return;
        terminal_ = true;
        cleanup();
    } catch (...) {
        writingContent_ = false;
        abort();
    }
}
void DownloadState::pull() {
    if (terminal_ || task_ || !stream_) return;
    // 以响应范围的起点加上已交给 writer 的长度定位，不能按已读取的长度跳过短写尾部。
    if (!buffer_) buffer_ = std::make_unique<TransferBlock>();
    requested_ = std::min(kTransferBlockBytes, *response_.length - sent_);
    expectedBuffer_ = buffer_.get();
    auto stream = stream_;
    auto submission =
        stream->pull(UploadOffset::from(static_cast<std::int64_t>(response_.offset + sent_)).value(), requested_,
                     buffer_, [weak = weak_from_this()](TaskCompletion<OwnedTransferBlock> result) {
                         if (auto state = weak.lock()) state->read(std::move(result));
                     });
    if (std::holds_alternative<AcceptedTask>(submission) ? static_cast<bool>(buffer_) : !buffer_) {
        abort();
        return;
    }
    accept(std::move(submission));
}
void DownloadState::read(TaskCompletion<OwnedTransferBlock> completed) {
    if (!begin(completed.taskId)) return;
    try {
        auto* result = std::get_if<Result<OwnedTransferBlock>>(&completed.outcome);
        if (!result || !*result) {
            abort();
            return;
        }
        auto block = std::move(*result).value();
        if (!block || block.get() != expectedBuffer_ || block->size != requested_ ||
            block->size > kTransferBlockBytes) {
            abort();
            return;
        }
        buffer_ = std::move(block);
        blockOffset_ = 0;
        pump();
    } catch (...) {
        abort();
    }
}
}  // namespace anof::http::internal
namespace anof::http {
muduox::net::HttpStreamCallback makeDownloadStream(TransferDispatcher& dispatcher, RequestContext context,
                                                   OpenDownloadCommand command, muduox::net::HttpHeaders conditions,
                                                   std::function<bool()> ready) {
    return [&dispatcher, context, command, conditions = std::move(conditions), ready = std::move(ready)](
               const auto&, const auto& writer) {
        return std::make_shared<internal::DownloadState>(dispatcher, context, command, conditions, ready, writer)
            ->callbacks();
    };
}
}  // namespace anof::http
