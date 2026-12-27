// 提供与目录变更共享提交结果的事件记录入口。

#pragma once
#include <anof/application/ports/DriveAuditRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransactionContext.h>
namespace anof::infrastructure::sqlite {
/// 在目录写事务内保存带操作者和请求身份的目录变更事件。
class SqliteDriveAuditRepository final : public DriveAuditRepository {
public:
    explicit SqliteDriveAuditRepository(SqliteTransactionContext& c) : context_(c) {}
    /// 写入一条目录审计，按动作类型保存单节点标识或复制的源根与副本根。
    Result<void> append(const DriveEvent&) override;

private:
    SqliteTransactionContext& context_;
};
}  // namespace anof::infrastructure::sqlite
