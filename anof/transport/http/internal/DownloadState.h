// 描述下载交换的单块读取、分段写入与取消状态。

#pragma once
#include <anof/transport/http/DownloadResponse.h>
#include <anof/transport/http/DownloadStream.h>
namespace anof::http::internal {
struct DownloadStateTestAccess;
/// 在 writer 所属循环推进一次下载，协调异步读取、速率额度和网络背压。
/// 交换回调持有状态。输入结束后提交打开任务，获准后才求值条件并按需读取正文。
/// 一次只移交一个块，已读块的剩余字节写完后才能再读。取消时若 writer 仍在借用块，须等写入返回再释放。
class DownloadState : public std::enable_shared_from_this<DownloadState> {
public:
    /// 保存下载命令和条件头，供输入结束后异步打开内容。须在 writer 所属循环构造，调度器须活过读取任务。
    DownloadState(TransferDispatcher&, RequestContext, OpenDownloadCommand, muduox::net::HttpHeaders,
                  std::function<bool()>, std::shared_ptr<muduox::net::HttpResponseWriter>);
    /// 为分享下载保留单次打开操作和首次正文通知，调用方不得在闭包中借用请求缓冲。
    DownloadState(std::function<TaskSubmission(Completion<OpenedDownload>)>, RequestId, OpenDownloadCommand,
                  muduox::net::HttpHeaders, std::function<bool()>, std::shared_ptr<muduox::net::HttpResponseWriter>,
                  std::function<void()>);
    /// 在共享状态建立后绑定输入结束及取消回调。
    muduox::net::HttpStreamCallbacks callbacks();

private:
    friend struct DownloadStateTestAccess;
    /// 仅记录网络背压阶段，速率额度耗尽由独立回调唤醒。
    enum class Wait { None,
                      Start,
                      Write,
                      Finish };
    /// 无正文输入完成后复查就绪并提交打开任务。
    void complete(const muduox::net::HttpRequest&);
    /// 消费授权结果和流，迟到时撤销已授予的资源。
    void open(TaskCompletion<OpenedDownload>);
    /// 按范围剩余长度移交唯一缓冲，上一块必须已写完。
    void pull();
    /// 核对归还的缓冲身份和请求长度后恢复发送。
    void read(TaskCompletion<OwnedTransferBlock>);
    /// 推进到下一次磁盘、额度或 writer 等待。
    void pump();
    /// 只在尚未选择响应时发送错误，否则中止。
    void fail(ProtocolError);
    /// 中止当前下载交换。若正在写入，等 writer 归还借用的块后再清理。
    void abort();
    /// 撤销网络回调并释放当前交换仍持有的资源。
    void cleanup();
    /// 关闭额度并取消流，底层读任务可能仍在运行。
    void releaseStream();
    /// 按任务 ID 消费一次完成通知。
    bool begin(std::uint64_t);
    /// 保存接纳句柄或处理同步拒绝。
    bool accept(TaskSubmission);
    /// 处理 writer 的一次操作结果，返回是否可继续发送。阻塞时记住恢复阶段，失败时中止交换。
    bool handle(muduox::net::HttpResponseWriter::Result, Wait);
    std::function<TaskSubmission(Completion<OpenedDownload>)> submit_;
    RequestId request_;
    std::function<void()> startedBody_;
    OpenDownloadCommand command_;
    muduox::net::HttpHeaders conditions_;
    std::function<bool()> ready_;
    std::shared_ptr<muduox::net::HttpResponseWriter> writer_;
    // 局部 shared 所有权只用于保护 consumed/setCancellationCallback 的同步重入。
    std::shared_ptr<anof::DownloadStream> stream_;
    std::unique_ptr<TransferByteAllowance> allowance_;
    bool waitingCredit_ = false;
    bool writingContent_ = false, abortAfterWrite_ = false;
    std::unique_ptr<TaskHandle> task_;
    OwnedTransferBlock buffer_;
    TransferBlock* expectedBuffer_ = nullptr;
    DownloadResponse response_;
    std::string errorBody_;
    /// sent_ 相对响应范围，blockOffset_ 相对当前块，requested_ 用于校验回传长度。
    std::size_t sent_ = 0, blockOffset_ = 0, requested_ = 0;
    Wait waiting_ = Wait::None;
    bool inputComplete_ = false, terminal_ = false, started_ = false, responding_ = false;
};
}  // namespace anof::http::internal
