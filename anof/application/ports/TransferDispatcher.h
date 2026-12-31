// 将上传控制请求和下载准备交给执行器，约定流缓冲区与完成通知的归属。

#pragma once
#include <anof/application/ports/TaskDispatcher.h>
#include <anof/application/ports/TransferByteAllowance.h>
#include <anof/application/ports/TransferFileStore.h>
#include <anof/application/transfer/TransferCommands.h>

namespace anof {
/// 流和磁盘工作之间移交的唯一缓冲区，每条流最多一块在途。
/// 在流所属的事件循环上调用 feed 或 pull。接纳后缓冲区随完成通知归还，
/// 即使取消也会延后通知一次。同步拒绝时所有权留在调用方，不会回调。
/// 关闭连接只停止继续生产，已有工作和尾槽清理结束后才能释放独占资格。
using OwnedTransferBlock = std::unique_ptr<TransferBlock>;

/// 独占一次追加操作，上一块完成前不得继续送入数据。
class PatchStream {
public:
    PatchStream() = default;
    PatchStream(const PatchStream&) = delete;
    PatchStream& operator=(const PatchStream&) = delete;
    virtual ~PatchStream() = default;  // 实现必须请求取消，不能遗失未退休工作。

    /// 读取流准备时绑定的代次，供识别过期工作。
    virtual UploadGeneration generation() const noexcept = 0;

    /// 向当前上传分段提交下一块数据。
    /// 接纳时移交缓冲区，拒绝时仍归调用者。在完成通知到达前不能再送入下一块。
    virtual TaskSubmission feed(OwnedTransferBlock& buffer, Completion<OwnedTransferBlock>) = 0;

    /// 结束当前分段，确认可用于下次续传的偏移。
    /// 仅在所有 feed 完成、总数等于声明长度后接纳；fdatasync + 原身份复验 + 提交后成功。
    /// 返回确认 offset；未知提交不截断。一次接纳后禁止第二次 finish/feed。
    virtual TaskSubmission finish(Completion<UploadOffset>) = 0;

    /// 停止生产新块，在途工作仍需完成清理。
    virtual void cancel() noexcept = 0;
};

/// 把可续写位置、流和字节额度一起交给所属事件循环。
struct PreparedPatch {
    UploadOffset offset;
    UploadGeneration generation;
    std::unique_ptr<PatchStream> stream;
    std::unique_ptr<TransferByteAllowance> allowance{};
};

/// 只有已授权的偏移冲突返回 offset；不能放进未授权通用错误 envelope。
struct PatchOffsetConflict {
    UploadOffset offset;
};

/// 区分可写流和经授权后返回的偏移冲突。
using PatchPreparation = std::variant<PreparedPatch, PatchOffsetConflict>;

/// 按需拉取原文数据，写端确认消费后才能继续。
class DownloadStream {
public:
    DownloadStream() = default;
    DownloadStream(const DownloadStream&) = delete;
    DownloadStream& operator=(const DownloadStream&) = delete;
    virtual ~DownloadStream() = default;

    /// 已完成 pin/open/type/length 检查才返回流。范围必须在描述长度内，count 1..64KiB。
    /// writer 未消费完返回块不得再次 pull；取消后拒绝新读，迟到任务仍退休。
    virtual TaskSubmission pull(UploadOffset, std::size_t count, OwnedTransferBlock& buffer,
                                Completion<OwnedTransferBlock>) = 0;

    /// 通知下载流本轮已被输出端接收的字节数。
    /// 仅报告 writer 实际 acceptedBytes，不能重复报告或超过上一块剩余量。
    /// 全块消费前拒绝下一次 pull；0不刷新无进展计时。
    virtual void consumed(std::size_t bytes) noexcept = 0;

    /// owner-loop通知禁用/无进展/停止取消；回调不得拥有stream，须幂等且无阻塞。
    virtual void setCancellationCallback(std::function<void()>) = 0;

    /// 停止生产新块，在途工作仍需完成清理。
    virtual void cancel() noexcept = 0;
};

/// 将下载描述与读取资源一起交付，元数据查询无需消费正文。
struct OpenedDownload {
    DownloadDescriptor descriptor;
    std::unique_ptr<DownloadStream> stream;
    std::unique_ptr<TransferByteAllowance> allowance{};
    // HEAD 和不支持的预览均不得携带流或额度。即使迟到，调用方也须取消已交付的流。
    ContentPresentation presentation{ Attachment{} };
};

/// 异步登记、查询和推进上传，提交成功仅表示已接纳。
class UploadDispatcher {
public:
    virtual ~UploadDispatcher() = default;

    /// 异步登记上传，接纳后延迟通知一次，同步拒绝时不回调。
    virtual TaskSubmission submit(RequestContext, CreateUploadCommand, Completion<UploadCreated>) = 0;

    /// 异步读取当前账户上传任务的已确认进度。
    virtual TaskSubmission submit(RequestContext, GetUploadCommand, Completion<UploadView>) = 0;

    /// 异步请求取消上传，物理清理可能稍后完成。
    virtual TaskSubmission submit(RequestContext, CancelUploadCommand, Completion<void>) = 0;

    /// 异步提交完整上传，允许重新指定发布位置。
    virtual TaskSubmission submit(RequestContext, CompleteUploadCommand, Completion<UploadCompletionAccepted>) = 0;

    /// 按原文偏移和本次长度申请独占续写。
    virtual TaskSubmission submit(RequestContext, PreparePatchCommand, Completion<PatchPreparation>) = 0;

    /// 异步读取实例存储账目与可用的磁盘采样。
    virtual TaskSubmission submit(RequestContext, GetStorageCommand, Completion<StorageView>) = 0;

    /// 按预期版本更新存储预算。
    virtual TaskSubmission submit(RequestContext, SetStorageBudgetCommand, Completion<StorageView>) = 0;
};

/// 在上传调度能力之外提供下载准备入口。
class TransferDispatcher : public UploadDispatcher {
public:
    using UploadDispatcher::submit;

    /// 异步准备下载，metadataOnly 可探测预览类型，但不向调用者交付正文。
    virtual TaskSubmission submit(RequestContext, OpenDownloadCommand, Completion<OpenedDownload>) = 0;
};
}  // namespace anof
