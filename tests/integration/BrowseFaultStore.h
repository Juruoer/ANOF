// 包装浏览仓储，在历史写入、审计和提交边界注入失败。

#pragma once
#include <anof/application/ports/BrowseMetadataStore.h>
namespace anof::testing::browse {
/// 在真实SQLite事务外注入审计失败/提交确认丢失，不模拟数据库回滚或自动重试。
struct FaultStore : BrowseMetadataStore {
    BrowseMetadataStore& inner;
    bool auditFailure = false, unknownCommit = false;
    unsigned commits = 0, hiddenAudits = 0;
    explicit FaultStore(BrowseMetadataStore& s) : inner(s) {}

    /// 将仓储访问转交给同一个被测事务，仅在指定边界改变结果。
    struct Transaction : BrowseTransaction, BrowseAuditRepository, DriveAuditRepository {
        std::unique_ptr<BrowseTransaction> tx;
        FaultStore& owner;
        Transaction(std::unique_ptr<BrowseTransaction> t, FaultStore& o) : tx(std::move(t)), owner(o) {}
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
        TreeRepository& tree() override { return tx->tree(); }
        TrashRepository& trash() override { return tx->trash(); }
        NodeAccountingRepository& nodeAccounting() override { return tx->nodeAccounting(); }
        UploadHistoryRepository& uploadHistory() override { return tx->uploadHistory(); }
        TrashPathRepository& trashPaths() override { return tx->trashPaths(); }
        BrowseAuditRepository& browseAudit() override { return *this; }
        DriveAuditRepository& driveAudit() override { return *this; }
        Result<void> append(const DriveEvent& e) override {
            auto written = tx->driveAudit().append(e);
            if (!written) return written;
            return owner.auditFailure ? Result<void>{ ErrorCode::InternalError } : Result<void>{};
        }
        Result<void> append(const UploadHistoryHiddenEvent& e) override {
            ++owner.hiddenAudits;
            auto written = tx->browseAudit().append(e);
            if (!written) return written;
            return owner.auditFailure ? Result<void>{ ErrorCode::InternalError } : Result<void>{};
        }

        /// 按注入条件返回故障，用底层状态区分真实写入与调用方看到的结果。
        Result<void> commit() override {
            ++owner.commits;
            auto result = tx->commit();
            return result && owner.unknownCommit ? Result<void>{ ErrorCode::CommitOutcomeUnknown } : result;
        }
    };
    Result<std::unique_ptr<BrowseTransaction>> beginBrowseWrite() override {
        auto tx = inner.beginBrowseWrite();
        if (!tx) return tx.error();
        return std::unique_ptr<BrowseTransaction>(new Transaction(std::move(tx).value(), *this));
    }
    Result<std::unique_ptr<BrowseReadSnapshot>> beginBrowseRead() override { return inner.beginBrowseRead(); }
    Result<std::unique_ptr<DriveTransaction>> beginDriveWrite() override { return inner.beginDriveWrite(); }
    Result<std::unique_ptr<DriveReadSnapshot>> beginDriveRead() override { return inner.beginDriveRead(); }
    Result<std::unique_ptr<TransferTransaction>> beginTransferWrite() override { return inner.beginTransferWrite(); }
    Result<std::unique_ptr<TransferReadSnapshot>> beginTransferRead() override { return inner.beginTransferRead(); }
    Result<std::unique_ptr<MetadataTransaction>> beginWrite() override { return inner.beginWrite(); }
    Result<std::unique_ptr<MetadataReadSnapshot>> beginRead() override { return inner.beginRead(); }
};
}  // namespace anof::testing::browse
