#pragma once
#include <anof/application/ports/AccountDeletionStore.h>
#include <anof/application/ports/DirectoryCopyRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteAccountDeletionRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteAuditRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteAuthorizationReader.h>
#include <anof/infrastructure/persistence/sqlite/SqliteBlobRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteBrowseRepositories.h>
#include <anof/infrastructure/persistence/sqlite/SqliteDriveAuditRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteIdentityAuditRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteInviteRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteNodeAccountingRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteNodeRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteQuotaRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteSessionRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteSettingsRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteSpaceRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteStorageRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransferAuditRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransferPolicy.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTrashRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTreeRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteUploadRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteUserRepository.h>
#include <anof/infrastructure/persistence/sqlite/internal/ContentRows.h>

namespace anof::infrastructure::sqlite {

// 内部事务实现；生产代码由 MetadataStore 创建，构造本身不启动 SQL 事务。
class SqliteMetadataTransaction final : public AccountDeletionTransaction, public TransferPolicyRepository, public DownloadConcurrencyRepository, public DirectoryCopyRepository, public ContentRepository {
public:
    Result<ContentBinding> contentBinding() override { return detail::ContentRows(context_).contentBinding(); }
    Result<ContentCheckpoint> checkpoint(UploadId id) override { return detail::ContentRows(context_).checkpoint(id); }
    Result<ContentCheckpoint> checkpoint(BlobId id) override { return detail::ContentRows(context_).checkpoint(id); }
    Result<VersionWindow> versions(ContentId id, VersionRange range) override { return detail::ContentRows(context_).versions(id, range); }
    Result<ByteCount> unwrittenPhysicalBytes() override { return detail::ContentRows(context_).unwrittenPhysicalBytes(); }
    Result<void> registerContent(UploadId id, const ContentDescriptor& descriptor) override { return detail::ContentRows(context_).registerContent(id, descriptor); }
    Result<void> confirmPatch(UploadId id, const ContentPatch& patch) override { return detail::ContentRows(context_).confirmPatch(id, patch); }
    Result<void> confirmSeal(UploadId id, UploadGeneration generation, const Sha256& hash) override { return detail::ContentRows(context_).confirmSeal(id, generation, hash); }
    Result<void> publishContent(UploadId id, UploadGeneration generation, BlobId blob) override { return detail::ContentRows(context_).publishContent(id, generation, blob); }
    Result<void> releaseContent(UploadId id, UploadGeneration generation) override { return detail::ContentRows(context_).releaseContent(id, generation); }
    Result<void> releaseContent(BlobId id) override { return detail::ContentRows(context_).releaseContent(id); }
    Result<void> insertContentBinding(ContentBinding binding) { return detail::insertBinding(context_, binding); }

    SqliteMetadataTransaction(SqliteConnection& connection, bool& storeActive, PasswordHashLimits limits);
    ~SqliteMetadataTransaction() override;
    Result<void> begin();
    Result<ConcurrencyLimitSetting> downloadLimit(UserId id) override { return policies_.downloadLimit(id); }
    Result<UploadLimitSetting> uploadLimit(UserId user) override { return policies_.uploadLimit(user); }
    Result<RateSetting> instanceRates() override { return policies_.instanceRates(); }
    Result<RateSetting> userRates(UserId user) override { return policies_.userRates(user); }
    Result<UploadLimitSetting> setUploadLimit(UserId user, Revision expected, std::optional<TransferCount> value, PolicyChangeActor actor) override {
        return policies_.setUploadLimit(user, expected, value, actor);
    }
    Result<ConcurrencyLimitSetting> setDownloadLimit(UserId id, Revision revision, std::optional<TransferCount> value, PolicyChangeActor actor) override {
        return policies_.setDownloadLimit(id, revision, value, actor);
    }
    Result<RateSetting> setInstanceRates(Revision expected, TransferRateOverrides value, PolicyChangeActor actor) override {
        return policies_.setInstanceRates(expected, value, actor);
    }
    Result<RateSetting> setUserRates(UserId user, Revision expected, TransferRateOverrides value, PolicyChangeActor actor) override {
        return policies_.setUserRates(user, expected, value, actor);
    }
    Result<NodeDetails> copyDirectory(const DirectoryCopyPlan& plan, RequestId request) override { return tree_.copyDirectory(plan, request); }
    AuthorizationReader& authorization() override { return authorization_; }
    SpaceRepository& spaces() override { return spaces_; }
    FileNodeRepository& nodes() override { return nodes_; }
    DriveQuotaRepository& quotas() override { return quotas_; }
    AuditRepository& directoryAudit() override { return audit_; }
    UserRepository& users() override { return users_; }
    SessionRepository& sessions() override { return sessions_; }
    InviteRepository& invites() override { return invites_; }
    SettingsRepository& settings() override { return settings_; }
    IdentityAuditRepository& identityAudit() override { return identityAudit_; }
    DriveUploadRepository& uploads() override { return uploads_; }
    LifecycleBlobRepository& blobs() override { return blobs_; }
    DriveStorageRepository& storage() override { return storage_; }
    TransferAuditRepository& transferAudit() override { return transferAudit_; }
    TreeRepository& tree() override { return tree_; }
    TrashRepository& trash() override { return trash_; }
    NodeAccountingRepository& nodeAccounting() override { return nodeAccounting_; }
    DriveAuditRepository& driveAudit() override { return driveAudit_; }
    UploadHistoryRepository& uploadHistory() override { return uploadHistory_; }
    TrashPathRepository& trashPaths() override { return trashPaths_; }
    BrowseAuditRepository& browseAudit() override { return browseAudit_; }
    AccountDeletionRepository& deletions() override { return deletions_; }
    Result<void> commit() override { return context_.commit(); }

private:
    SqliteTransactionContext context_;
    SqliteTransferPolicy policies_{context_};
    SqliteAccountDeletionRepository deletions_;
    SqliteTreeRepository tree_;
    SqliteTrashRepository trash_;
    SqliteNodeAccountingRepository nodeAccounting_;
    SqliteDriveAuditRepository driveAudit_;
    SqliteAuthorizationReader authorization_;
    SqliteSpaceRepository spaces_;
    SqliteNodeRepository nodes_;
    SqliteQuotaRepository quotas_;
    SqliteAuditRepository audit_;
    SqliteUserRepository users_;
    SqliteSessionRepository sessions_;
    SqliteInviteRepository invites_;
    SqliteSettingsRepository settings_;
    SqliteIdentityAuditRepository identityAudit_;
    SqliteUploadRepository uploads_;
    SqliteBlobRepository blobs_;
    SqliteStorageRepository storage_;
    SqliteTransferAuditRepository transferAudit_;
    SqliteUploadHistoryRepository uploadHistory_;
    SqliteTrashPathRepository trashPaths_;
    SqliteBrowseAuditRepository browseAudit_;
};

}  // namespace anof::infrastructure::sqlite
