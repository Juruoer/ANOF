// 描述上传各阶段、下载准备和传输管理所用的命令与结果。

#pragma once
#include <anof/application/RequestContext.h>
#include <anof/application/transfer/UploadPresentation.h>
#include <anof/core/Page.h>
#include <anof/domain/drive/Blob.h>
#include <anof/domain/drive/NodeAccounting.h>
#include <anof/domain/transfer/Preview.h>
#include <anof/domain/transfer/Storage.h>
#include <anof/domain/transfer/Upload.h>

namespace anof {
/// 按客户端操作号登记上传，相同请求重试时复用原任务。
struct CreateUploadCommand {
    OperationId clientUploadId;
    UploadCreateParameters parameters;
};

/// 读取当前账户上传任务的已确认进度。
struct GetUploadCommand {
    UploadId id;
};

/// 请求取消上传，物理清理可能稍后完成。
struct CancelUploadCommand {
    UploadId id;
};

/// 提交完整上传，允许重新指定发布位置。
struct CompleteUploadCommand {
    UploadId id;
    std::optional<UploadTarget> target;
};

/// 按原文偏移和本次长度申请独占续写。
struct PreparePatchCommand {
    UploadId id;
    UploadOffset offset;
    ByteCount length;
};

/// HEAD 同样打开并核对文件，但不占传输槽，返回空 stream。
struct OpenDownloadCommand {
    NodeId id;
    bool metadataOnly = false;
    ContentPurpose purpose = ContentPurpose::Attachment;
};

/// 读取实例存储账目与可用的磁盘采样。
struct GetStorageCommand {};

/// 绑定实例及预算版本，防止依据陈旧读数修改其他实例。
struct StorageCondition {
    InstanceId instance;
    Revision revision;
};

/// 按预期版本更新存储预算。
struct SetStorageBudgetCommand {
    StorageCondition condition;
    ByteCount budget;
};

/// wire DTO 不泄露 generation、内部路径、取消标志及清理责任。
struct UploadView {
    InstanceId instanceId;
    UploadId id;
    OperationId clientUploadId;
    SpaceId spaceId;
    UploadTarget target;
    FileLength length;
    UploadOffset offset;
    std::optional<Sha256> expectedSha256;
    std::optional<Sha256> actualSha256;
    UploadState state;
    std::optional<NodeId> resultNodeId;
    UtcTime createdAt;
    UtcTime lastProgressAt;
    UtcTime expiresAt;
    std::optional<UtcTime> terminalAt;
    std::optional<TransferFailure> lastError;
    UploadPresentation presentation;
    std::optional<UtcTime> resultDeletedAt = {};
};

/// 区分新建、命中既有记录和创建仍在进行。
enum class UploadCreateDisposition { Created,
                                     Existing,
                                     Creating };

/// 将登记结果与任务快照一起交给调用方。
struct UploadCreated {
    UploadView upload;
    UploadCreateDisposition disposition;
};

/// 区分已接纳发布请求和已完成发布。
enum class UploadCompleteDisposition { Accepted,
                                       Completed };

/// 返回接纳时可见的进度，只有 Completed 表明已经完成。
struct UploadCompletionAccepted {
    UploadView upload;
    UploadCompleteDisposition disposition;
};

/// 记录一次可用空间采样及其安全余量，后续写入前可能已变化。
struct DiskSample {
    ByteCount free;
    ByteCount safetyMargin;
    UtcTime sampledAt;
};

/// 并列展示预算、节点和回收统计，磁盘采样缺失时不能当成零。
struct StorageView {
    InstanceId instanceId;
    StorageSnapshot accounting;
    // null=UNAVAILABLE，三个采样字段一起有/无；预算事务与磁盘采样非同一快照。
    std::optional<DiskSample> disk;
    GcStatistics gc{};
    NodeAccounting nodes{};
};

/// 绑定本次下载使用的文件名和存储对象，避免分块读取时重新解析路径。
struct DownloadDescriptor {
    NodeId nodeId;
    std::string name;
    Blob blob;
};
}  // namespace anof
