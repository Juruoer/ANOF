// 约定 HTTP 错误分类、响应正文归属和通用 JSON 输出。

#pragma once

#include <anof/application/drive/CreateDirectory.h>
#include <anof/application/ports/TaskDispatcher.h>
#include <anof/domain/sharing/MaskedSharerName.h>
#include <muduox/net/http/HttpResponse.h>

#include <cstddef>
#include <string>

namespace anof::http {

/// 普通控制请求的字节上限，专用响应可显式指定其他上限。
inline constexpr std::size_t kMaxJsonBytes = 64 * 1024;
/// 区分线上状态或错误详情不同的失败，包括提交结果未知。
enum class ProtocolError {
    CookieModeDisabled,
    RequestOriginRejected,
    CsrfRequired,
    IntegrityError,
    LoginConflict,
    InvalidCredentials,
    AccountDisabled,
    InviteUnavailable,
    UserLimitReached,
    Forbidden,
    PreconditionFailed,
    PreconditionRequired,
    SessionLimitReached,
    InvalidArgument,
    InvalidName,
    Unauthenticated,
    NotFound,
    ParentNotDirectory,
    DepthLimitExceeded,
    NameConflict,
    QuotaExceeded,
    QuotaLimitExceeded,
    ConcurrentModification,
    RequestTooLarge,
    UnsupportedMediaType,
    PreviewUnsupported,
    ShareKeyConflict,
    ShareLimitReached,
    SharePasswordRequired,
    SharePasswordInvalid,
    VisitLimitReached,
    RateLimited,
    CommitOutcomeUnknown,
    InternalError,
    TemporarilyUnavailable,
    StorageFull,
    TransferStorageFull,
    LengthRequired,
    UploadKeyConflict,
    UploadOffsetMismatch,
    UploadLengthMismatch,
    UploadBusy,
    UploadIncomplete,
    UploadStateConflict,
    UploadCommitInProgress,
    StorageBudgetExceeded,
    UploadTerminated,
    UserActiveUploadLimit,
    InstanceActiveUploadLimit,
    UserUploadRecordLimit,
    InstanceUploadRecordLimit,
    DownloadConcurrencyLimitReached,
    UploadConcurrencyLimitReached,
    NotAFile,
    CrossSpaceMove,
    DirectoryCycle,
    TreeLimitExceeded,
    NodeLimitReached,
    RestoreTargetUnavailable,
    QueryLimitExceeded,
};

/// 映射业务完成错误，操作专有冲突由相应处理器先行区分。
ProtocolError protocolError(ErrorCode code);
/// 映射未获接纳的同步拒绝，此时不再等待任务回调。
ProtocolError protocolError(SubmitError error);

/// 保存一次控制响应的头部和已编码正文，可供流式发送或通过 buffered 转为缓冲响应。
/// 流式发送时 headers 不含正文，未设置 omitLength 时以 body.size() 声明长度。
struct JsonResponse {
    muduox::net::HttpResponse headers{ false };
    std::string body;
    // HEAD 上传成功不声明表示长度；错误仍使用实际 JSON 长度。
    bool omitLength = false;
    /// 生成自有缓冲响应，close 指定是否关闭连接。
    muduox::net::HttpResponse buffered(bool close) const;
};

/// 构造协议错误响应，只公开固定消息、关联 ID 和允许的错误详情。
JsonResponse errorResponse(ProtocolError error, RequestId requestId);
/// 仅为已授权的缺密码挑战编码来源，其他错误不得附加显示名。
JsonResponse shareChallengeResponse(const MaskedSharerName&, RequestId);
/// 核对创建结果后输出新目录的位置和初始标签。
Result<JsonResponse> createdDirectoryResponse(const CreateDirectoryResult& result, RequestId requestId);
/// 根据当前接纳状态生成就绪探针响应，暂停接纳时返回服务不可用。
JsonResponse healthResponse(bool ready, RequestId requestId);
/// 报告 HTTP 服务存活，不访问存储。
JsonResponse liveResponse(RequestId requestId);
/// 输出带六位小数的 UTC 时间，年份无法表示时返回错误。
Result<std::string> formatUtcTimestamp(UtcTime time);

}  // namespace anof::http
