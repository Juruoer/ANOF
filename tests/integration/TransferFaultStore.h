// 在传输测试中注入提交和后续读取故障。

#pragma once
#include <anof/application/ports/AccountDeletionStore.h>
#include <anof/application/ports/ContentStore.h>
#include <anof/application/ports/DirectoryCopyRepository.h>
#include <anof/application/ports/ShareRepository.h>
#include <anof/application/ports/TransferPolicyRepository.h>

#include <atomic>
namespace anof::test {
/// 在提交前或提交后注入故障，跨线程统计命中次数。
struct CommitFault {
    std::atomic<bool> armed{ false };
    bool afterCommit = true;
    std::atomic<unsigned> calls{ 0 };
    std::atomic<bool> failBrowseReads{ false };
    std::atomic<bool> failBrowseAfterCommit{ false };
};

/// 包装真实连接，让读取和提交故障可独立控制。
class TransferFaultStore final : public AccountDeletionStore {
    /// 所有仓储共用底层事务，故障只改变指定阶段的可观察结果。
    struct Transaction final : BrowseTransaction, ContentRepository, TransferPolicyRepository, DownloadConcurrencyRepository, DirectoryCopyRepository, ShareRepository {
        std::unique_ptr<BrowseTransaction> tx;
        CommitFault& fault;
        Transaction(std::unique_ptr<BrowseTransaction> t, CommitFault& f) : tx(std::move(t)), fault(f) {}
        /// 分享与树写入共用底层事务。只改变提交回执，不旁路凭据与名额检查。
        ShareRepository& shares() { return dynamic_cast<ShareRepository&>(*tx); }
        Result<ShareKeyId> shareKeyId() override { return shares().shareKeyId(); }
        Result<std::optional<ShareInfo>> findShare(ShareId id) override { return shares().findShare(id); }
        Result<std::optional<ShareInfo>> findShareByKey(UserId u, OperationId id) override { return shares().findShareByKey(u, id); }
        Result<std::optional<ShareCredentials>> credentials(ShareId id) override { return shares().credentials(id); }
        Result<Page<ShareInfo, SharePosition>> listShares(UserId u, PageSize n, std::optional<SharePosition> p) override { return shares().listShares(u, n, p); }
        Result<ShareCounts> shareCounts(UserId u, UtcTime at) override { return shares().shareCounts(u, at); }
        Result<SharedNode> resolve(ShareId id, NodeId node, UtcTime now) override { return shares().resolve(id, node, now); }
        Result<Page<SharedNode, ChildPosition>> children(ShareId id, NodeId parent, UtcTime now, PageSize n, std::optional<ChildPosition> p) override { return shares().children(id, parent, now, n, p); }
        Result<void> createShare(const ShareInfo& info, const ShareCredentials& c, const SharingSettings& settings, RequestId request) override { return shares().createShare(info, c, settings, request); }
        Result<void> recordReveal(UserId u, ShareId id, RequestId r, UtcTime now) override { return shares().recordReveal(u, id, r, now); }
        Result<bool> revokeShare(UserId u, ShareId id, RequestId r, UtcTime now) override { return shares().revokeShare(u, id, r, now); }
        Result<void> deleteShare(UserId u, ShareId id, RequestId r, UtcTime now) override { return shares().deleteShare(u, id, r, now); }
        Result<void> revokeSubtree(NodeId n, UtcTime now) override { return shares().revokeSubtree(n, now); }
        Result<void> revokeOwner(UserId u, UtcTime now) override { return shares().revokeOwner(u, now); }
        Result<void> observe(ShareId id, ShareObservation event) override { return shares().observe(id, event); }
        Result<std::size_t> maintainShares(UtcTime now, ShareDays days, PageSize n) override { return shares().maintainShares(now, days, n); }
        ContentRepository& contents() { return dynamic_cast<ContentRepository&>(*tx); }
        Result<ContentBinding> contentBinding() override { return contents().contentBinding(); }
        Result<ContentCheckpoint> checkpoint(UploadId id) override { return contents().checkpoint(id); }
        Result<ContentCheckpoint> checkpoint(BlobId id) override { return contents().checkpoint(id); }
        Result<VersionWindow> versions(ContentId id, VersionRange r) override { return contents().versions(id, r); }
        Result<ByteCount> unwrittenPhysicalBytes() override { return contents().unwrittenPhysicalBytes(); }
        Result<void> registerContent(UploadId id, const ContentDescriptor& c) override {
            return contents().registerContent(id, c);
        }
        Result<void> confirmPatch(UploadId id, const ContentPatch& p) override { return contents().confirmPatch(id, p); }
        Result<void> confirmSeal(UploadId id, UploadGeneration g, const Sha256& h) override {
            return contents().confirmSeal(id, g, h);
        }
        Result<void> publishContent(UploadId id, UploadGeneration g, BlobId b) override {
            return contents().publishContent(id, g, b);
        }
        Result<void> releaseContent(UploadId id, UploadGeneration g) override { return contents().releaseContent(id, g); }
        Result<void> releaseContent(BlobId id) override { return contents().releaseContent(id); }
        TransferPolicyRepository& policies() { return dynamic_cast<TransferPolicyRepository&>(*tx); }
        Result<ConcurrencyLimitSetting> downloadLimit(UserId user) override {
            return dynamic_cast<DownloadConcurrencyRepository&>(*tx).downloadLimit(user);
        }
        Result<ConcurrencyLimitSetting> setDownloadLimit(UserId user, Revision revision, std::optional<TransferCount> limit,
                                                         PolicyChangeActor actor) override {
            return dynamic_cast<DownloadConcurrencyRepository&>(*tx).setDownloadLimit(user, revision, limit, actor);
        }
        Result<UploadLimitSetting> uploadLimit(UserId user) override { return policies().uploadLimit(user); }
        Result<RateSetting> instanceRates() override { return policies().instanceRates(); }
        Result<RateSetting> userRates(UserId user) override { return policies().userRates(user); }
        Result<UploadLimitSetting> setUploadLimit(UserId id, Revision rev, std::optional<TransferCount> v, PolicyChangeActor actor) override {
            return policies().setUploadLimit(id, rev, v, actor);
        }
        Result<RateSetting> setInstanceRates(Revision rev, TransferRateOverrides v, PolicyChangeActor actor) override {
            return policies().setInstanceRates(rev, v, actor);
        }
        Result<RateSetting> setUserRates(UserId id, Revision rev, TransferRateOverrides v, PolicyChangeActor actor) override {
            return policies().setUserRates(id, rev, v, actor);
        }
        Result<NodeDetails> copyDirectory(const DirectoryCopyPlan& plan, RequestId request) override {
            return dynamic_cast<DirectoryCopyRepository&>(*tx).copyDirectory(plan, request);
        }
        TrashPathRepository& trashPaths() override { return tx->trashPaths(); }
        TreeRepository& tree() override { return tx->tree(); }
        TrashRepository& trash() override { return tx->trash(); }
        DriveAuditRepository& driveAudit() override { return tx->driveAudit(); }
        NodeAccountingRepository& nodeAccounting() override { return tx->nodeAccounting(); }
        AuthorizationReader& authorization() override { return tx->authorization(); }
        UserRepository& users() override { return tx->users(); }
        SessionRepository& sessions() override { return tx->sessions(); }
        InviteRepository& invites() override { return tx->invites(); }
        SpaceRepository& spaces() override { return tx->spaces(); }
        FileNodeRepository& nodes() override { return tx->nodes(); }
        DriveQuotaRepository& quotas() override { return tx->quotas(); }
        SettingsRepository& settings() override { return tx->settings(); }
        AuditRepository& directoryAudit() override { return tx->directoryAudit(); }
        IdentityAuditRepository& identityAudit() override { return tx->identityAudit(); }
        DriveUploadRepository& uploads() override { return tx->uploads(); }
        LifecycleBlobRepository& blobs() override { return tx->blobs(); }
        DriveStorageRepository& storage() override { return tx->storage(); }
        TransferAuditRepository& transferAudit() override { return tx->transferAudit(); }

        /// 按注入时机决定是否执行真实提交，以模拟丢失回执。
        Result<void> commit() override {
            if (!fault.armed.exchange(false)) {
                auto result = tx->commit();
                if (result && fault.failBrowseAfterCommit.exchange(false)) fault.failBrowseReads = true;
                return result;
            }
            ++fault.calls;
            if (fault.afterCommit) {
                auto result = tx->commit();
                if (!result) return result;
            }
            return ErrorCode::CommitOutcomeUnknown;
        }
    };
    std::unique_ptr<TransferMetadataStore> store_;
    CommitFault& fault_;

public:
    TransferFaultStore(std::unique_ptr<TransferMetadataStore> store, CommitFault& fault)
        : store_(std::move(store)), fault_(fault) {}
    // 后台注销巡检共用这条连接。直接转发，避免巡检误触为前台提交准备的故障。
    Result<std::unique_ptr<AccountDeletionReadSnapshot>> beginDeletionRead() override {
        auto* store = dynamic_cast<AccountDeletionStore*>(store_.get());
        if (!store) return ErrorCode::InternalError;
        return store->beginDeletionRead();
    }
    Result<std::unique_ptr<AccountDeletionTransaction>> beginDeletionWrite() override {
        auto* store = dynamic_cast<AccountDeletionStore*>(store_.get());
        if (!store) return ErrorCode::InternalError;
        return store->beginDeletionWrite();
    }
    Result<std::unique_ptr<TransferReadSnapshot>> beginTransferRead() override { return store_->beginTransferRead(); }
    Result<std::unique_ptr<DriveReadSnapshot>> beginDriveRead() override {
        auto* drive = dynamic_cast<DriveMetadataStore*>(store_.get());
        if (!drive) return ErrorCode::InternalError;
        return drive->beginDriveRead();
    }
    Result<std::unique_ptr<BrowseReadSnapshot>> beginBrowseRead() override {
        if (fault_.failBrowseReads) return ErrorCode::Retryable;
        auto* browse = dynamic_cast<BrowseMetadataStore*>(store_.get());
        if (!browse) return ErrorCode::InternalError;
        return browse->beginBrowseRead();
    }
    Result<std::unique_ptr<BrowseTransaction>> beginBrowseWrite() override {
        auto* browse = dynamic_cast<BrowseMetadataStore*>(store_.get());
        if (!browse) return ErrorCode::InternalError;
        auto tx = browse->beginBrowseWrite();
        if (!tx) return tx.error();
        return std::unique_ptr<BrowseTransaction>(new Transaction(std::move(tx).value(), fault_));
    }
    Result<std::unique_ptr<DriveTransaction>> beginDriveWrite() override {
        auto tx = beginBrowseWrite();
        if (!tx) return tx.error();
        return std::unique_ptr<DriveTransaction>(std::move(tx).value());
    }
    Result<std::unique_ptr<TransferTransaction>> beginTransferWrite() override {
        auto tx = beginDriveWrite();
        if (!tx) return tx.error();
        return std::unique_ptr<TransferTransaction>(std::move(tx).value());
    }
    Result<std::unique_ptr<MetadataReadSnapshot>> beginRead() override {
        auto read = beginTransferRead();
        if (!read) return read.error();
        return std::unique_ptr<MetadataReadSnapshot>(std::move(read).value());
    }
    Result<std::unique_ptr<MetadataTransaction>> beginWrite() override {
        auto tx = beginTransferWrite();
        if (!tx) return tx.error();
        return std::unique_ptr<MetadataTransaction>(std::move(tx).value());
    }
};
}  // namespace anof::test
