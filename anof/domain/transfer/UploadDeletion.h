// 保存上传历史删除后的防重证据，不保留文件名、路径、摘要和业务结果。
#pragma once
#include <anof/domain/transfer/TransferPolicy.h>
namespace anof {
inline constexpr std::size_t kMaxUploadDeletionEvidence = 1000000;

/// 与业务记录独立的原键占用。只有到期且残余文件责任解除后才允许重新使用原键。
struct UploadDeletion {
    UserId user;
    OperationId clientUploadId;
    UploadId upload;
    UtcTime deletedAt, forgetAfter;

    /// 由已授权的终态上传生成。历史删除不改变原始遗忘期限。
    static Result<UploadDeletion> from(const Upload& u, UtcTime now) {
        if (!isTerminal(u.state)) return ErrorCode::UploadStateConflict;
        if (!u.terminalAt || !u.forgetAfter || *u.forgetAfter <= *u.terminalAt) return ErrorCode::IntegrityError;
        return UploadDeletion{ u.userId, u.clientUploadId, u.id, std::max(now, *u.terminalAt), *u.forgetAfter };
    }

    /// 到期只解除防重要求，尚未结算的文件不能因此丢失。
    bool mayPrune(UtcTime now, bool cleanupPending) const noexcept {
        return !cleanupPending && now >= forgetAfter;
    }
};
}  // namespace anof
