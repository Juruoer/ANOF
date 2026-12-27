// 在传输测试中注入提交和后续读取故障。

#pragma once
#include <anof/application/ports/BrowseMetadataStore.h>
#include <anof/application/ports/ContentStore.h>
#include <anof/application/ports/DirectoryCopyRepository.h>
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
class TransferFaultStore final : public BrowseMetadataStore {
    /// 所有仓储共用底层事务，故障只改变指定阶段的可观察结果。
    struct Transaction final : BrowseTransaction, ContentRepository, TransferPolicyRepository, DownloadConcurrencyRepository, DirectoryCopyRepository {
        std::unique_ptr<BrowseTransaction> tx;
        CommitFault& fault;
        Transaction(std::unique_ptr<BrowseTransaction> t, CommitFault& f) : tx(std::move(t)), fault(f) {}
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
        UploadHistoryRepository& uploadHistory() override { return tx->uploadHistory(); }
        TrashPathRepository& trashPaths() override { return tx->trashPaths(); }
        BrowseAuditRepository& browseAudit() override { return tx->browseAudit(); }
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
