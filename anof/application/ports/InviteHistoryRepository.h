// 在邀请历史事务中读取密钥标识、隐藏记录和追加访问审计。

#pragma once

#include <anof/domain/identity/InviteHistory.h>

namespace anof {
/// 读取邀请的内部记录，供回看和隐藏前核对邀请状态。
/// 通过快照或事务的 invites() 借用。历史列表不得直接暴露此记录。
class InviteHistoryReader {
public:
    virtual ~InviteHistoryReader() = default;

    /// 读取持久化的密钥标识，供回看前核对。
    virtual Result<InviteKeyId> inviteKeyId() = 0;

    /// 读取历史状态，已隐藏时不再提供密文。
    virtual Result<std::optional<InviteHistoryRecord>> history(InviteId) = 0;
};

/// 区分回看明文和隐藏记录的审计用途。
enum class InviteAccessAction { Revealed,
                                Hidden };

/// 记录管理员对邀请历史的操作，不能包含邀请码明文。
struct InviteAccessEvent {
    RequestId request;
    UtcTime occurredAt;
    UserId actor;
    InviteId invite;
    InviteAccessAction action;
};

/// 写入共用调用者的元数据事务，仅首次隐藏时由调用者追加审计。
class InviteHistoryRepository : public InviteHistoryReader {
public:
    /// 按当前有效性决定是否隐藏，重复操作沿用首次隐藏时间。
    virtual Result<InviteHideResult> hide(InviteId, UtcTime now) = 0;

    /// 随回看或隐藏操作追加审计，不能保存邀请码。
    virtual Result<void> appendAccess(const InviteAccessEvent&) = 0;
};
}  // namespace anof
