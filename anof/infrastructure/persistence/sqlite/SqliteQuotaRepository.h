// 为私有空间和公共贡献提供相同的原子额度操作。

#pragma once
#include <anof/application/ports/DriveMetadataStore.h>
#include <anof/application/ports/TransferMetadataStore.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransactionContext.h>

namespace anof::infrastructure::sqlite {

/// 管理空间和贡献账户的字节与节点额度。每次变更同时处理两个维度。
/// 先预留，再按结果转为已用或归还。所有操作借用当前事务，不能跨事务复用额度快照。
class SqliteQuotaRepository final : public DriveQuotaRepository {
public:
    explicit SqliteQuotaRepository(SqliteTransactionContext& context) : context_(context) {}
    /// 按空间或贡献账户读取双维账目。
    Result<QuotaSnapshot> get(const QuotaScope&) override;
    /// 创建初始额度，不能覆盖已有归属。
    Result<void> insert(const QuotaScope&, const QuotaSnapshot&) override;
    /// 按版本同时更新两项上限，必须覆盖已用与预留总和。
    Result<QuotaSnapshot> setLimit(const QuotaScope&, Revision expected, QuotaDelta) override;
    /// 直接计入已使用额度，任一维不足都不能部分更新。
    Result<void> chargeUsed(const QuotaScope& scope, QuotaDelta delta) override;
    /// 为未发布内容保留额度，不计入已用。
    Result<void> reserve(const QuotaScope&, QuotaDelta) override;
    /// 将已有预留转为已用，保持二者总和不变。
    Result<void> commitReservation(const QuotaScope&, QuotaDelta) override;
    /// 只归还未使用的预留。
    Result<void> releaseReservation(const QuotaScope&, QuotaDelta) override;

    /// 从已用量扣除永久移除的内容。
    Result<void> releaseUsed(const QuotaScope&, QuotaDelta) override;

private:
    /// 调整所属账本的预留。模式 0 增加预留，1 转为已用，2 归还预留。
    Result<void> reservation(const QuotaScope&, QuotaDelta, int);
    /// 把已验证的整组额度写回同一归属。
    Result<void> update(const QuotaScope&, const QuotaSnapshot&);
    SqliteTransactionContext& context_;
};

}  // namespace anof::infrastructure::sqlite
