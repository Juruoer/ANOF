#pragma once

#include <anof/domain/identity/Invite.h>

#include <variant>

namespace anof {
struct InviteKeyId {
    std::array<std::uint8_t, 32> bytes;
};
struct HiddenInvite {
    UtcTime hiddenAt;
};
struct InviteHistoryRecord {
    InviteInfo info;
    InviteDigest digest;
    std::variant<SealedInvite, HiddenInvite> history;
};
struct InviteHideResult {
    UtcTime hiddenAt;
    bool changed;
};

inline Result<InviteHideResult> decideInviteHide(const InviteHistoryRecord& row, UtcTime now) {
    if (const auto* prior = std::get_if<HiddenInvite>(&row.history))
        return InviteHideResult{ prior->hiddenAt, false };
    if (inviteStatusRank(row.info, now) == InviteStatusRank::Valid) return ErrorCode::InviteStillValid;
    return InviteHideResult{ nondecreasingEventTime(now, row.info.createdAt, row.info.revokedAt.value_or(row.info.createdAt)),
                             true };
}
}  // namespace anof
