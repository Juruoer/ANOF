// 将首次设置写入与运行期间的默认额度变更分开。

#pragma once

#include <anof/application/ports/InstanceSettingsRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransactionContext.h>

namespace anof::infrastructure::sqlite {
/// 保存实例设置并按版本更新注册默认额度。引导时写入单例，后续修改不改动已有账户账本。
/// 仓储借用当前事务，由调用方提交。
class SqliteSettingsRepository final : public SettingsRepository {
public:
    explicit SqliteSettingsRepository(SqliteTransactionContext& context) : context_(context) {}
    /// 读取全局单例，空值表示尚无设置。
    Result<std::optional<InstanceSettings>> get() override;
    /// 核对共享设置版本后仅替换注册默认额度，不改在册用户账本。
    Result<QuotaDefaultsChange> replaceQuotaDefaults(QuotaDefaultsTag expected, const QuotaDefaults&) override;
    /// 引导期间写入初始设置，不能覆盖已有单例。
    Result<void> insertBootstrap(const InstanceSettings&) override;

private:
    SqliteTransactionContext& context_;
};
}  // namespace anof::infrastructure::sqlite
