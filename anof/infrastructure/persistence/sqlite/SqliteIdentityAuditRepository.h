// 提供身份事务内的类型化审计写入。

#pragma once

#include <anof/application/ports/IdentityAuditRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransactionContext.h>

namespace anof::infrastructure::sqlite {
/// 在账户、会话或邀请变更所属的事务中保存身份审计。仓储不得比事务上下文存活更久。
class SqliteIdentityAuditRepository final : public IdentityAuditRepository {
public:
    explicit SqliteIdentityAuditRepository(SqliteTransactionContext& context) : context_(context) {}
    /// 按事件类型写入相关标识和业务字段，不持久化凭据明文。
    Result<void> append(const IdentityEvent&) override;

private:
    SqliteTransactionContext& context_;
};
}  // namespace anof::infrastructure::sqlite
