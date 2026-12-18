#pragma once

#include <anof/domain/identity/InviteHistory.h>

namespace anof {
// Borrowed from invites() on a snapshot or transaction. Never expose this record to a listing.
class InviteHistoryReader {
public:
    virtual ~InviteHistoryReader() = default;
    virtual Result<InviteKeyId> inviteKeyId() = 0;
    virtual Result<std::optional<InviteHistoryRecord>> history(InviteId) = 0;
};

enum class InviteAccessAction { Revealed, Hidden };
struct InviteAccessEvent {
    RequestId request;
    UtcTime occurredAt;
    UserId actor;
    InviteId invite;
    InviteAccessAction action;
};

// All writes use the caller's MetadataTransaction. The caller audits only the first hide.
class InviteHistoryRepository : public InviteHistoryReader {
public:
    virtual Result<InviteHideResult> hide(InviteId, UtcTime now) = 0;
    virtual Result<void> appendAccess(const InviteAccessEvent&) = 0;
};
}  // namespace anof
