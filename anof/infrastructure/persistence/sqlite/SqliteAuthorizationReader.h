// 将会话有效性复核放在实际业务读写所用的事务内。

#pragma once

#include <anof/application/ports/AuthorizationReader.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransactionContext.h>

namespace anof::infrastructure::sqlite {

/// 在所属事务内复核访问身份，不能缓存结果供其他事务授权。
class SqliteAuthorizationReader final : public AuthorizationReader {
public:
    explicit SqliteAuthorizationReader(SqliteTransactionContext& context) : context_(context) {}
    /// 按当前时间检查会话和账户，返回本次访问使用的主体。
    Result<Principal> requireActiveSession(const SessionCredential& credential, UtcTime now) override;

private:
    SqliteTransactionContext& context_;
};

}  // namespace anof::infrastructure::sqlite
