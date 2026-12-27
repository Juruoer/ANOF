// 将注销申请与进度查询交给异步执行器，区分受理和清理完成。

#pragma once

#include <anof/application/RequestContext.h>
#include <anof/application/identity/AccountDeletionCommands.h>
#include <anof/application/ports/TaskDispatcher.h>
#include <anof/domain/identity/AccountDeletion.h>

namespace anof {
/// 异步受理账户注销请求并查询后台清理进度。
/// 与 IdentityDispatcher 使用相同的接纳、取消与完成约定；密码随命令移交给 worker。
class AccountDeletionDispatcher {
public:
    virtual ~AccountDeletionDispatcher() = default;

    /// 异步受理本人或管理员提出的注销，清理另行推进。
    virtual TaskSubmission submit(RequestContext, RequestAccountDeletion, Completion<AccountDeletionStatus>) = 0;

    /// 异步读取指定注销任务的进度与阻塞原因。
    virtual TaskSubmission submit(RequestContext, GetAccountDeletion, Completion<AccountDeletionStatus>) = 0;
};
}  // namespace anof
