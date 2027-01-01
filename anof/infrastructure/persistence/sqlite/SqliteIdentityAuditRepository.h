// 提供身份事务内的类型化审计写入。

#pragma once

#include <anof/application/ports/ActivityRepository.h>
#include <anof/application/ports/IdentityAuditRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransactionContext.h>

namespace anof::infrastructure::sqlite {
/// 在账户、会话或邀请变更所属的事务中保存身份审计。仓储不得比事务上下文存活更久。
class SqliteIdentityAuditRepository final : public IdentityAuditRepository, public FailedLoginRepository {
public:
    explicit SqliteIdentityAuditRepository(SqliteTransactionContext& context) : context_(context) {}
    /// 按事件类型写入相关标识和业务字段，不持久化凭据明文。
    Result<void> append(const IdentityEvent&) override;

    /// 仅对仍启用且三个版本与验密快照一致的原账户追加失败采样。
    Result<bool> appendIfCurrent(const FailedLoginSample&) override;

private:
    SqliteTransactionContext& context_;
};
}  // namespace anof::infrastructure::sqlite
