// 保存上传最初的登记参数、当前发布目标和跨阶段恢复所需的持久状态。

#pragma once
#include <anof/core/Clock.h>
#include <anof/core/Id.h>
#include <anof/domain/transfer/TransferValues.h>
#include <anof/domain/transfer/UploadSettings.h>

#include <optional>

namespace anof {
/// 上传的持久阶段，连接断开本身不会把任务转入终态。
enum class UploadState { Creating,
                         Open,
                         Verifying,
                         Ready,
                         Committing,
                         Completed,
                         Cancelled,
                         Expired,
                         Failed };

/// 指出恢复时应从临时区还是对象区查找文件。
enum class StagingLocation { Temporary,
                             Object };

/// 记录上传未能继续或发布的业务原因。
enum class TransferFailure {
    NameConflict,
    ParentNotDirectory,
    DepthLimitExceeded,
    NotFound,
    ChecksumMismatch,
    UploadCancelled,
    UploadExpired,
    UserDisabled,
    StorageFull,
    TemporarilyUnavailable,
    InternalError,
    CommitOutcomeUnknown
};

/// 指定目标父目录和单个文件名，尚未占用该名称。
struct UploadTarget {
    NodeId parentId;
    std::string name;
    friend bool operator==(const UploadTarget& a, const UploadTarget& b) {
        return a.parentId == b.parentId && a.name == b.name;
    }
};

/// 用于判断同一客户端操作号下的请求是否与首次登记一致。
struct UploadCreateParameters {
    SpaceId spaceId;
    UploadTarget target;
    FileLength length;
    std::optional<Sha256> expectedSha256;
    friend bool operator==(const UploadCreateParameters& a, const UploadCreateParameters& b) {
        return a.spaceId == b.spaceId && a.target == b.target && a.length == b.length && a.expectedSha256 == b.expectedSha256;
    }
};

/// 上传的持久快照，已确认偏移决定可续传的位置。
/// 落盘可能领先于确认进度，清理也可能晚于业务终态。
struct Upload {
    UploadId id;
    UserId userId;
    OperationId clientUploadId;
    // 重放登记按 original 比较。发布前可以修改 target，不能连带改写最初的去重依据。
    UploadCreateParameters original;
    UploadTarget target;
    UploadOffset durableOffset;
    UploadState state;
    UploadGeneration generation;
    std::optional<Sha256> actualSha256;
    std::optional<BlobId> pendingBlobId;
    StagingLocation location;
    std::optional<NodeId> resultNodeId;
    UtcTime createdAt;
    UtcTime lastProgressAt;
    UtcTime expiresAt;
    std::optional<UtcTime> terminalAt;
    std::optional<TransferFailure> lastError;
    bool cancelRequested = false;
    // 终态仍可能占用物理预留。清理确认之前即使已到历史保留期限也不能删除记录。
    bool cleanupPending = false;
    std::optional<UtcTime> resultDeletedAt = {};
    std::optional<UploadDeadline> deadline{};
    std::optional<UtcTime> forgetAfter{};
};

/// 按创建时刻和标识继续扫描，避免相同时刻的记录互相遮挡。
struct UploadPosition {
    UtcTime createdAt;
    UploadId id;
};

/// 同时给出账户与实例的活动数和保留数，供登记检查。
struct UploadCounts {
    std::size_t activeUser, activeGlobal, retainedUser, retainedGlobal;
};

/// 条件更新须同时匹配状态、代次和偏移，防止迟到任务覆盖新进度。
struct UploadMatch {
    UploadState state;
    UploadGeneration generation;
    UploadOffset offset;
};
}  // namespace anof
