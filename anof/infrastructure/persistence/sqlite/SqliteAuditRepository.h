// 提供与目录创建共同提交的审计写入。

#pragma once

#include <anof/application/ports/AuditRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransactionContext.h>

namespace anof::infrastructure::sqlite {

/// 记录新建目录事件。仓储借用创建目录的写事务，记录失败会阻止变更提交。
class SqliteAuditRepository final : public AuditRepository {
public:
    explicit SqliteAuditRepository(SqliteTransactionContext& context) : context_(context) {}
    /// 写入一条新建目录事件，保留操作者和原始请求身份。
    Result<void> append(const DirectoryCreatedEvent& event) override;

private:
    SqliteTransactionContext& context_;
};

}  // namespace anof::infrastructure::sqlite
