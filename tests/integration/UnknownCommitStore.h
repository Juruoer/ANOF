// 模拟数据库已完成写入但调用方未能确认提交的情况。

#pragma once

#include <anof/application/ports/TransferMetadataStore.h>

namespace anof::testing {
/// The real transaction commits; only its acknowledgement is replaced.
struct UnknownTransaction : TransferTransaction {
    std::unique_ptr<MetadataTransaction> inner;
    explicit UnknownTransaction(std::unique_ptr<MetadataTransaction> value) : inner(std::move(value)) {}
    NodeAccountingRepository& nodeAccounting() override { return inner->nodeAccounting(); }
    AuthorizationReader& authorization() override { return inner->authorization(); }
    UserRepository& users() override { return inner->users(); }
    SessionRepository& sessions() override { return inner->sessions(); }
    InviteRepository& invites() override { return inner->invites(); }
    SpaceRepository& spaces() override { return inner->spaces(); }
    FileNodeRepository& nodes() override { return dynamic_cast<TransferTransaction&>(*inner).nodes(); }
    ReservationQuotaRepository& quotas() override { return dynamic_cast<TransferTransaction&>(*inner).quotas(); }
    UploadRepository& uploads() override { return dynamic_cast<TransferTransaction&>(*inner).uploads(); }
    BlobRepository& blobs() override { return dynamic_cast<TransferTransaction&>(*inner).blobs(); }
    StorageRepository& storage() override { return dynamic_cast<TransferTransaction&>(*inner).storage(); }
    TransferAuditRepository& transferAudit() override { return dynamic_cast<TransferTransaction&>(*inner).transferAudit(); }
    SettingsRepository& settings() override { return inner->settings(); }
    AuditRepository& directoryAudit() override { return inner->directoryAudit(); }
    IdentityAuditRepository& identityAudit() override { return inner->identityAudit(); }

    /// 向调用方模拟提交结果不明，底层效果由后续读取核实。
    Result<void> commit() override {
        auto result = inner->commit();
        return result ? Result<void>{ ErrorCode::CommitOutcomeUnknown } : result;
    }
};

/// 在真实存储外模拟提交结果不明，便于重连后核对效果。
struct UnknownStore final : MetadataStore {
    std::unique_ptr<MetadataStore> owned;
    MetadataStore& inner;
    explicit UnknownStore(std::unique_ptr<MetadataStore> value) : owned(std::move(value)), inner(*owned) {}
    explicit UnknownStore(MetadataStore& value) : inner(value) {}
    Result<std::unique_ptr<MetadataReadSnapshot>> beginRead() override { return inner.beginRead(); }
    Result<std::unique_ptr<MetadataTransaction>> beginWrite() override {
        auto result = inner.beginWrite();
        if (!result) return result.error();
        return std::unique_ptr<MetadataTransaction>(new UnknownTransaction(std::move(result).value()));
    }
};
}  // namespace anof::testing
