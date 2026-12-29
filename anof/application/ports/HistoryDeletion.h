// 通过当前写事务删除上传或邀请记录，防重证据与用户可见历史分开管理。
#pragma once
#include <anof/core/Page.h>
#include <anof/domain/transfer/UploadDeletion.h>

namespace anof {
/// 由 uploads() 的读写视图实现。在同一快照内先查证据再决定是否展示或重新登记。
class UploadDeletionReader {
public:
    virtual ~UploadDeletionReader() = default;
    /// 查找本人尚未遗忘的登记键。仍有证据时必须拒绝同键登记。
    virtual Result<std::optional<UploadDeletion>> deletionByKey(UserId, OperationId) = 0;
    /// 内部恢复可核对待清理上传，普通查询不得返回残行。
    virtual Result<std::optional<UploadDeletion>> deletionById(UserId, UploadId) = 0;
};

/// 通过 TransferTransaction::uploads() 借用。删除、审计和两层计数必须共用当前提交。
class UploadDeletionRepository : public UploadDeletionReader {
public:
    /// 核对本人终态并删除历史，写入防重证据和审计。待清理时只释放业务名额。
    /// 无记录或已删除返回 NotFound。证据达到独立保护上限且清理无效时返回 Retryable。
    virtual Result<void> deleteHistory(UserId, UploadId, RequestId, UtcTime) = 0;
    /// 有界清除责任已解除的残行和已到期的防重证据，返回实际处理条数。
    virtual Result<std::size_t> pruneDeleted(UtcTime, PageSize) = 0;
    /// 在注销清理事务内分批移除无剩余责任的原键，返回处理条数。
    virtual Result<std::size_t> forgetDeletedByUser(UserId, PageSize) = 0;
};

/// 由写事务的 invites() 实现。权限及操作者复验由调用方在同一事务完成。
class InviteDeletionRepository {
public:
    virtual ~InviteDeletionRepository() = default;
    /// 删除任何状态的邀请及回看材料，同时记录管理员操作。重复删除返回 NotFound。
    virtual Result<void> deleteInvite(UserId administrator, InviteId, RequestId, UtcTime) = 0;
};
}  // namespace anof
