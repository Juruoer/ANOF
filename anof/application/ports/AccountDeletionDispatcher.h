#pragma once

#include <anof/application/RequestContext.h>
#include <anof/application/identity/AccountDeletionCommands.h>
#include <anof/application/ports/TaskDispatcher.h>
#include <anof/domain/identity/AccountDeletion.h>

namespace anof {
// 与 IdentityDispatcher 使用相同的接纳、取消与完成约定；密码随命令移交给 worker。
class AccountDeletionDispatcher {
public:
    virtual ~AccountDeletionDispatcher() = default;
    virtual TaskSubmission submit(RequestContext, RequestAccountDeletion, Completion<AccountDeletionStatus>) = 0;
    virtual TaskSubmission submit(RequestContext, GetAccountDeletion, Completion<AccountDeletionStatus>) = 0;
};
}  // namespace anof
