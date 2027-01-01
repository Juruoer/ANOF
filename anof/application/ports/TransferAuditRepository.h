// 记录上传发布、传输管理和存储变化所需的审计事实。

#pragma once
#include <anof/core/SettingChange.h>
#include <anof/domain/transfer/Upload.h>

namespace anof {
/// 区分需要留痕的传输阶段。
enum class TransferEventKind { Create,
                               AcceptComplete,
                               Publish,
                               Cancel,
                               Expire,
                               Fail,
                               StorageLimit };

/// 记录一次传输状态变化及其请求来源。
struct TransferEvent {
    TransferEventKind kind;
    RequestId requestId;
    // 后台恢复事件可无交互 actor，但必须有 upload；预算变更必须有 actor。
    std::optional<UserId> actor;
    std::optional<UploadId> upload;
    UtcTime occurredAt;
    std::optional<TransferFailure> failure;
    /// 仅实例内容预算变更携带前后字节数。
    std::optional<SettingChange<ByteCount>> budget{};
};

/// 将传输事件写入对应的业务事务。
class TransferAuditRepository {
public:
    virtual ~TransferAuditRepository() = default;

    /// 在本次传输元数据事务中追加事件，不能替代业务状态更新。
    virtual Result<void> append(const TransferEvent&) = 0;
};
}  // namespace anof
