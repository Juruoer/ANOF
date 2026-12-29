// 定义各层传递的错误类别，调用者据此区分业务拒绝、存储故障和结果未知。

#pragma once

namespace anof {

/// 调用方据此决定如何处理失败，尤其要区分已拒绝和无法确认提交结果。
enum class ErrorCode {
    InvalidArgument,
    InvalidName,
    LoginConflict,
    InviteUnavailable,
    UserLimitReached,
    Forbidden,
    PreconditionFailed,
    PreconditionRequired,
    SessionLimitReached,
    RateLimited,  // 已接纳的多阶段任务可在身份读取后触发限流。
    Unauthenticated,
    NotFound,
    ParentNotDirectory,
    DepthLimitExceeded,
    NameConflict,
    QuotaExceeded,
    UploadKeyConflict,
    UploadOffsetMismatch,
    UploadLengthMismatch,
    UploadBusy,
    UploadIncomplete,
    UploadStateConflict,
    UploadCommitInProgress,
    StorageBudgetExceeded,
    UploadTerminated,
    UploadConcurrencyLimitReached,
    NotAFile,
    Conflict,
    Retryable,
    StorageFull,
    CommitOutcomeUnknown,
    IntegrityError,
    InternalError,
    CrossSpaceMove,
    DirectoryCycle,
    TreeLimitExceeded,
    NodeLimitReached,
    RestoreTargetUnavailable,
    QueryLimitExceeded,
    UserActiveUploadLimit,
    InstanceActiveUploadLimit,
    UserUploadRecordLimit,
    InstanceUploadRecordLimit,
    DownloadConcurrencyLimitReached,
    InvalidCredentials,
    AccountDisabled,
    ShareKeyConflict,
    ShareLimitReached,
    SharePasswordRequired,
    SharePasswordInvalid
};

/// 端口只传播稳定分类；后端诊断由适配层记录，不能泄漏到业务响应。
struct Error {
    ErrorCode code;
};

}  // namespace anof
