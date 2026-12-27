// 组合事务内可借用的各业务仓储和内容操作。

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

/// 将同一次业务写入涉及的仓储、计量和审计组织为一个 SQLite 事务。
/// 仓储创建对象并调用 begin 后才取得写事务。各端口返回的仓储引用只在本次事务内有效。
/// 提交前统一验证关联状态，未提交的活动事务在析构时回滚。提交结果未知时须另行查证。
class SqliteMetadataTransaction final : public AccountDeletionTransaction,
                                        public TransferPolicyRepository,
                                        public DownloadConcurrencyRepository,
                                        public DirectoryCopyRepository,
                                        public ContentRepository {
public:
    /// 读取当前数据库记录的内容格式与密钥标识。
    Result<ContentBinding> contentBinding() override { return detail::ContentRows(context_).contentBinding(); }
    /// 从当前事务读取尚归上传持有的确认点。
    Result<ContentCheckpoint> checkpoint(UploadId id) override { return detail::ContentRows(context_).checkpoint(id); }
    /// 从当前事务读取已移交对象的确认点。
    Result<ContentCheckpoint> checkpoint(BlobId id) override { return detail::ContentRows(context_).checkpoint(id); }
    /// 在本次写事务内复制指定块范围的版本信息。
    Result<VersionWindow> versions(ContentId id, VersionRange range) override { return detail::ContentRows(context_).versions(id, range); }
    /// 统计仍由上传持有的全部物理预留，不按原文进度折减。
    Result<ByteCount> unwrittenPhysicalBytes() override { return detail::ContentRows(context_).unwrittenPhysicalBytes(); }
    /// 为已登记的上传建立独占的内容归属。
    Result<void> registerContent(UploadId id, const ContentDescriptor& descriptor) override {
        return detail::ContentRows(context_).registerContent(id, descriptor);
    }
    /// 保存已同步增量，调用者仍须在本事务内同步更新上传进度。
    Result<void> confirmPatch(UploadId id, const ContentPatch& patch) override { return detail::ContentRows(context_).confirmPatch(id, patch); }
    /// 把核验后的原文摘要绑定到当前上传代次。
    Result<void> confirmSeal(UploadId id, UploadGeneration generation, const Sha256& hash) override {
        return detail::ContentRows(context_).confirmSeal(id, generation, hash);
    }
    /// 只转移内容归属，磁盘对象应已按发布意图完成移动。
    Result<void> publishContent(UploadId id, UploadGeneration generation, BlobId blob) override {
        return detail::ContentRows(context_).publishContent(id, generation, blob);
    }
    /// 按代次解除已进入清理的上传对内容的占用。
    Result<void> releaseContent(UploadId id, UploadGeneration generation) override {
        return detail::ContentRows(context_).releaseContent(id, generation);
    }
    /// 解除删除阶段对象的内容归属，并级联清理版本页。
    Result<void> releaseContent(BlobId id) override { return detail::ContentRows(context_).releaseContent(id); }
    /// 登记实例内容格式和密钥绑定，仅用于首次引导。
    Result<void> insertContentBinding(ContentBinding binding) { return detail::insertBinding(context_, binding); }

    /// 为同一次写入装配各成员仓储，借用连接和占用标记。构造本身不启动事务。
    SqliteMetadataTransaction(SqliteConnection& connection, bool& storeActive, PasswordHashLimits limits);
    ~SqliteMetadataTransaction() override;
    /// 在已装配的连接上启动写事务，每个对象只能尝试一次。
    Result<void> begin();
    /// 读取账户下载并发覆盖和版本，未设置时保留继承状态。
    Result<ConcurrencyLimitSetting> downloadLimit(UserId id) override { return policies_.downloadLimit(id); }
    /// 读取账户上传并发覆盖和版本，未设置时保留继承状态。
    Result<UploadLimitSetting> uploadLimit(UserId user) override { return policies_.uploadLimit(user); }
    /// 读取实例当前的上传和下载默认速率及共享版本。
    Result<RateSetting> instanceRates() override { return policies_.instanceRates(); }
    /// 读取账户双向速率覆盖和版本，保留显式不限速的设置。
    Result<RateSetting> userRates(UserId user) override { return policies_.userRates(user); }
    /// 按预期版本修改账户上传并发上限并记录审计，空值恢复继承。
    Result<UploadLimitSetting> setUploadLimit(UserId user, Revision expected, std::optional<TransferCount> value,
                                              PolicyChangeActor actor) override {
        return policies_.setUploadLimit(user, expected, value, actor);
    }
    /// 按预期版本修改账户下载并发上限并记录审计，空值恢复继承。
    Result<ConcurrencyLimitSetting> setDownloadLimit(UserId id, Revision revision, std::optional<TransferCount> value,
                                                     PolicyChangeActor actor) override {
        return policies_.setDownloadLimit(id, revision, value, actor);
    }
    /// 按共享版本更新实例的双向默认速率并记录审计。
    Result<RateSetting> setInstanceRates(Revision expected, TransferRateOverrides value, PolicyChangeActor actor) override {
        return policies_.setInstanceRates(expected, value, actor);
    }
    /// 更新账户的双向速率覆盖并记录审计，保留继承和显式不限速的区别。
    Result<RateSetting> setUserRates(UserId user, Revision expected, TransferRateOverrides value, PolicyChangeActor actor) override {
        return policies_.setUserRates(user, expected, value, actor);
    }
    /// 按复制计划写入整棵目录并记录根节点事件。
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
    /// 检查目录成员关系后提交全部仓储变更。结果未知时须重开连接确认。
    Result<void> commit() override { return context_.commit(); }

private:
    SqliteTransactionContext context_;
    SqliteTransferPolicy policies_{ context_ };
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
