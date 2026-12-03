#pragma once
#include <anof/application/ports/DeletionListingStore.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransactionContext.h>

namespace anof::infrastructure::sqlite {
namespace detail {
std::string deletionListingSql(bool filtered, bool after);
}
class SqliteAccountDeletionRepository final : public AccountDeletionRepository {
public:
    explicit SqliteAccountDeletionRepository(SqliteTransactionContext& context) : context_(context) {}
    Result<DeletionListPage> listDeletions(const DeletionListing&);
    Result<std::optional<AccountLifecycle>> lifecycle(UserId) override;
    Result<std::optional<AccountDeletionTask>> findTask(UserId) override;
    Result<Page<AccountDeletionTask, UserId>> unfinished(PageSize, std::optional<UserId>) override;
    Result<Page<Upload, UploadId>> transferResponsibilities(UserId, PageSize, std::optional<UploadId>) override;
    Result<AccountDeletionTask> accept(const AcceptAccountDeletion&) override;
    Result<AccountDeletionTask> finishTransfers(DeletionCondition, UtcTime) override;
    Result<AccountDeletionTask> purgePrivateBatch(DeletionCondition, UtcTime) override;
    Result<AccountDeletionTask> finalize(DeletionCondition, UtcTime) override;
    Result<AccountDeletionTask> block(DeletionCondition, DeletionBlockReason, UtcTime) override;
    Result<AccountDeletionTask> resume(DeletionCondition, UtcTime) override;

private:
    Result<AccountDeletionTask> expected(DeletionCondition, bool blocked = false);
    Result<AccountDeletionTask> save(const AccountDeletionTask&, DeletionProgress, UtcTime);
    Result<void> transfersClear(UserId);
    Result<void> finalizable(UserId);
    SqliteTransactionContext& context_;
};
}  // namespace anof::infrastructure::sqlite
