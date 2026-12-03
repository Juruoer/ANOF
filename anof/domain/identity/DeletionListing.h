#pragma once

#include <anof/core/Page.h>
#include <anof/domain/identity/AccountDeletion.h>
#include <anof/domain/identity/IdentityValues.h>

namespace anof {
enum class DeletionState { Processing, Blocked, Completed };
struct DeletionPosition {
    UtcTime acceptedAt;
    UserId userId;
};
struct DeletionListItem {
    AccountDeletionStatus status;
    std::optional<LoginName> loginName;
};
using DeletionListPage = Page<DeletionListItem, DeletionPosition>;
}  // namespace anof
