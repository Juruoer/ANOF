// 随身份、会话和额度变更写入审计事件。

#pragma once

#include <anof/core/Result.h>
#include <anof/domain/identity/IdentityEvent.h>

namespace anof {
/// 随账户或会话变更提交审计，避免出现孤立的成功记录。
class IdentityAuditRepository {
public:
    virtual ~IdentityAuditRepository() = default;

    /// 在变更身份记录的同一事务内追加事件。
    virtual Result<void> append(const IdentityEvent&) = 0;
};
}  // namespace anof
