#pragma once
#include <anof/application/ports/TransferPolicyRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransactionContext.h>

namespace anof::infrastructure::sqlite {
class SqliteTransferPolicy final : public TransferPolicyRepository, public DownloadConcurrencyRepository {
public:
    explicit SqliteTransferPolicy(SqliteTransactionContext& context) : context_(context) {}
    Result<UploadLimitSetting> uploadLimit(UserId) override;
    Result<ConcurrencyLimitSetting> downloadLimit(UserId) override;
    Result<ConcurrencyLimitSetting> setDownloadLimit(UserId, Revision, std::optional<TransferCount>, PolicyChangeActor) override;
    Result<RateSetting> instanceRates() override;
    Result<RateSetting> userRates(UserId) override;
    Result<UploadLimitSetting> setUploadLimit(UserId, Revision, std::optional<TransferCount>, PolicyChangeActor) override;
    Result<RateSetting> setInstanceRates(Revision, TransferRateOverrides, PolicyChangeActor) override;
    Result<RateSetting> setUserRates(UserId, Revision, TransferRateOverrides, PolicyChangeActor) override;

private:
    SqliteTransactionContext& context_;
};
}  // namespace anof::infrastructure::sqlite
