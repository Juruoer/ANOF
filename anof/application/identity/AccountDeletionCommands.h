#pragma once

#include <anof/application/identity/AccountCommands.h>

namespace anof {
struct DeleteOwnAccount {};
struct DeleteManagedAccount {
    UserId target;
};
struct RequestAccountDeletion {
    std::variant<DeleteOwnAccount, DeleteManagedAccount> scope;
    AccountCondition expected;
    PasswordInput currentPassword;
    AuthenticationSource source;
};
struct GetAccountDeletion {
    UserId target;
};
}  // namespace anof
