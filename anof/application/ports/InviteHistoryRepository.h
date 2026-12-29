// 在邀请历史事务中读取密钥标识和追加访问审计。

#pragma once

#include <anof/domain/identity/InviteHistory.h>

namespace anof {
/// 读取邀请的内部记录，供回看前核对邀请状态。
/// 通过快照或事务的 invites() 借用。历史列表不得直接暴露此记录。
class InviteHistoryReader {
public:
    virtual ~InviteHistoryReader() = default;

    /// 读取持久化的密钥标识，供回看前核对。
    virtual Result<InviteKeyId> inviteKeyId() = 0;

    /// 读取邀请及其密文，删除后返回空。
    virtual Result<std::optional<InviteHistoryRecord>> history(InviteId) = 0;
};

/// 记录管理员回看邀请的操作，不包含邀请码明文。
struct InviteAccessEvent {
    RequestId request;
    UtcTime occurredAt;
    UserId actor;
    InviteId invite;
};

/// 写入共用调用者的元数据事务，回看必须先提交审计。
class InviteHistoryRepository : public InviteHistoryReader {
public:
    /// 追加回看审计，不能保存邀请码。
    virtual Result<void> appendAccess(const InviteAccessEvent&) = 0;
};
}  // namespace anof
