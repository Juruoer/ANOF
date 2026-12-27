// 提供实例物理预算、上传预留与保留字节的事务操作。

#pragma once
#include <anof/application/ports/DriveMetadataStore.h>
#include <anof/application/ports/StorageRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransactionContext.h>
namespace anof::infrastructure::sqlite {
/// 记录实例的物理存储预算、预留和保留量。
/// 上传先预留，发布时把预留转为保留量。释放物理占用与扣减用户逻辑额度分别计量。
class SqliteStorageRepository final : public DriveStorageRepository {
public:
    explicit SqliteStorageRepository(SqliteTransactionContext& c) : context_(c) {}
    /// 返回预算、已保留量、预留量及版本。
    Result<StorageSnapshot> get() override;
    /// 核对版本后替换总预算，仍须覆盖已承担的责任。
    Result<StorageSnapshot> setBudget(Revision, ByteCount) override;
    /// 登记物理字节预留，实际磁盘可用量由文件层另查。
    Result<void> reserve(ByteCount) override;
    /// 归还不再承担的上传预留。
    Result<void> releaseReservation(ByteCount) override;
    /// 将指定预留转入已保留量，不重复计费。
    Result<void> publishReservation(ByteCount) override;

    /// 结束对象保留责任后从已保留量扣除。
    Result<void> releaseRetained(ByteCount) override;

private:
    SqliteTransactionContext& context_;
};
}  // namespace anof::infrastructure::sqlite
