// 提供账户并发与账户或实例速率的快照读取和条件更新。

#pragma once
#include <anof/application/ports/TransferPolicyRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransactionContext.h>

namespace anof::infrastructure::sqlite {
/// 读取和更新账户并发限制、实例默认速率及账户速率覆盖。
/// 更新时在同一事务核对版本并追加审计，未覆盖与显式不限速分开保存。
class SqliteTransferPolicy final : public TransferPolicyRepository, public DownloadConcurrencyRepository {
public:
    explicit SqliteTransferPolicy(SqliteTransactionContext& context) : context_(context) {}
    /// 读取指定用户的上传并发覆盖和版本。
    Result<UploadLimitSetting> uploadLimit(UserId) override;
    /// 读取指定用户的下载并发覆盖和版本。
    Result<ConcurrencyLimitSetting> downloadLimit(UserId) override;
    /// 按版本设置下载并发，空值恢复继承。
    Result<ConcurrencyLimitSetting> setDownloadLimit(UserId, Revision, std::optional<TransferCount>, PolicyChangeActor) override;
    /// 查询在线实例默认速率，不读取启动配置。
    Result<RateSetting> instanceRates() override;
    /// 取得指定账户双向速率覆盖及版本。
    Result<RateSetting> userRates(UserId) override;
    /// 按版本设置上传并发，空值恢复继承。
    Result<UploadLimitSetting> setUploadLimit(UserId, Revision, std::optional<TransferCount>, PolicyChangeActor) override;
    /// 按共享版本替换实例双向速率默认值。
    Result<RateSetting> setInstanceRates(Revision, TransferRateOverrides, PolicyChangeActor) override;
    /// 对原用户身份更新双向速率，不能按复用的登录名继承。
    Result<RateSetting> setUserRates(UserId, Revision, TransferRateOverrides, PolicyChangeActor) override;

private:
    SqliteTransactionContext& context_;
};
}  // namespace anof::infrastructure::sqlite
