#pragma once

#include <anof/application/batch/BatchCommands.h>
#include <anof/application/identity/IdentityCommands.h>
#include <anof/application/ports/TaskDispatcher.h>

namespace anof {
struct RevealInviteCommand {
    InviteId id;
};
struct HideInviteCommand {
    InviteId id;
};
struct RevealedInvite {
    InviteInfo invite;
    SecretToken token;
};
struct InviteVisibility {
    InviteId id;
    UtcTime hiddenAt;
};

// Same owner-loop submission and retirement rules as IdentityDispatcher.
class InviteHistoryDispatcher {
public:
    virtual ~InviteHistoryDispatcher() = default;
    virtual TaskSubmission submit(RequestContext, RevealInviteCommand, Completion<RevealedInvite>) = 0;
    virtual TaskSubmission submit(RequestContext, HideInviteCommand, Completion<InviteVisibility>) = 0;
    virtual TaskSubmission submit(RequestContext, HideInvitesBatch, Completion<BatchReply<InviteId>>) = 0;
};
}  // namespace anof
