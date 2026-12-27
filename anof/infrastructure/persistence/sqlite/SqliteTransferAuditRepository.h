// 提供上传与对象变更的审计写入。

#pragma once
#include <anof/application/ports/TransferAuditRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransactionContext.h>
namespace anof::infrastructure::sqlite {
/// 在上传或对象变更所属的事务中追加传输事件，使状态与审计共享提交结果。
class SqliteTransferAuditRepository final : public TransferAuditRepository {
public:
    explicit SqliteTransferAuditRepository(SqliteTransactionContext& c) : context_(c) {}
    /// 将事件类型及相关资源标识写入传输审计。
    Result<void> append(const TransferEvent&) override;

private:
    SqliteTransactionContext& context_;
};
}  // namespace anof::infrastructure::sqlite
