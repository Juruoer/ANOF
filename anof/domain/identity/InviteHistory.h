// 表示可回看的邀请及隐藏回执，按邀请当前状态决定是否允许隐藏。

#pragma once

#include <anof/domain/identity/Invite.h>

#include <variant>

namespace anof {
/// 标识用于保护邀请码的密钥，不能代替密钥本身。
struct InviteKeyId {
    std::array<std::uint8_t, 32> bytes;
};

/// 标记已从邀请历史中隐藏的记录，只保留首次隐藏时间，不再携带可回看的密文。
struct HiddenInvite {
    UtcTime hiddenAt;
};

/// 可见记录含密文，隐藏后只保留隐藏标记，摘要仍用于定位邀请。
struct InviteHistoryRecord {
    InviteInfo info;
    InviteDigest digest;
    std::variant<SealedInvite, HiddenInvite> history;
};

/// 返回首次隐藏时间，changed 区分首次执行和重复请求。
struct InviteHideResult {
    UtcTime hiddenAt;
    bool changed;
};

/// 拒绝隐藏有效邀请，重复请求沿用首次隐藏时刻。
inline Result<InviteHideResult> decideInviteHide(const InviteHistoryRecord& row, UtcTime now) {
    if (const auto* prior = std::get_if<HiddenInvite>(&row.history))
        return InviteHideResult{ prior->hiddenAt, false };
    if (inviteStatusRank(row.info, now) == InviteStatusRank::Valid) return ErrorCode::InviteStillValid;
    return InviteHideResult{ nondecreasingEventTime(now, row.info.createdAt, row.info.revokedAt.value_or(row.info.createdAt)),
                             true };
}
}  // namespace anof
