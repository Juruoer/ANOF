#include <anof/application/drive/MaintenanceService.h>
#include <anof/application/maintenance/internal/FsckSupport.h>
#include <anof/application/ports/AccountDeletionStore.h>
#include <anof/application/transfer/ContentTransfer.h>
#include <anof/application/transfer/UploadService.h>
#include <anof/infrastructure/config/TomlInstanceConfiguration.h>
#include <anof/infrastructure/storage/local/LocalMaintenanceFileStore.h>
#include <anof/runtime/InstanceIdentity.h>
#include <anof/runtime/OfflineRecovery.h>
#include <sodium.h>
namespace anof::runtime {
namespace {
using namespace maintenance;
template <class T>
T value(const MaintenanceContext& c, Result<T> r) {
    if (!r) {
        auto e = failure(c, r.error().code == ErrorCode::CommitOutcomeUnknown ? MaintenanceError::CommitOutcomeUnknown : MaintenanceError::IntegrityError, MaintenanceStage::Recover);
        if (r.error().code == ErrorCode::CommitOutcomeUnknown) e.outcome = MaintenanceOutcome::Unknown;
        throw e;
    }
    return std::move(r).value();
}
void value(const MaintenanceContext& c, Result<void> r) {
    if (!r) {
        auto e = failure(c, r.error().code == ErrorCode::CommitOutcomeUnknown ? MaintenanceError::CommitOutcomeUnknown : MaintenanceError::IntegrityError, MaintenanceStage::Recover);
        if (r.error().code == ErrorCode::CommitOutcomeUnknown) e.outcome = MaintenanceOutcome::Unknown;
        throw e;
    }
}
template <class T>
T file(const MaintenanceContext& c, FileResult<T> r) {
    if (auto* e = std::get_if<TransferFileError>(&r)) {
        auto code = *e == TransferFileError::UnknownEffect ? MaintenanceError::PublicationOutcomeUnknown : *e == TransferFileError::NoSpace ? MaintenanceError::StorageFull
                                                                                                                                            : MaintenanceError::IntegrityError;
        auto out = failure(c, code, MaintenanceStage::Recover);
        if (*e == TransferFileError::UnknownEffect) out.outcome = MaintenanceOutcome::Unknown;
        throw out;
    }
    return std::move(std::get<T>(r));
}

/// 只校验已经确认的前缀，不能将未提交的尾部并入恢复依据。
Sha256 readPrefix(const MaintenanceContext& c, ContentTransfer& fs, TransferFileHandle& handle, UploadOffset end) {
    auto hash = file(c, fs.beginHash());
    TransferBlock block;
    struct Wipe {
        TransferBlock& block;
        ~Wipe() { sodium_memzero(&block, sizeof(block)); }
    } wipe{ block };
    for (std::int64_t at = 0; at < end.value();) {
        check(c, MaintenanceStage::Recover);
        auto count = static_cast<std::size_t>(std::min<std::int64_t>(kTransferBlockBytes, end.value() - at));
        file(c, fs.read(handle, UploadOffset::from(at).value(), count, block));
        if (block.size != count) throw failure(c, MaintenanceError::IntegrityError);
        file(c, fs.updateHash(*hash, block));
        at += static_cast<std::int64_t>(count);
    }
    return file(c, fs.finishHash(std::move(hash)));
}

/// 在实例独占期间执行计划列出的恢复动作，不启动在线调度器。
class Recovery final : public MaintenanceRecovery {
public:
    explicit Recovery(const ContentProtection& keys) : keys_(keys) {}

private:
    const ContentProtection& keys_;

    /// 按计划指定的上传及现场证据继续未完成的阶段。
    MaintenanceResult<void> resume(const MaintenanceContext& c, const InstanceLease& lease, const ResumeUpload& p) override {
        bool effects = false;
        try {
            check(c, MaintenanceStage::Recover);
            auto r = value(c, makeInstanceMetadataResources(lease, keys_));
            auto* store = dynamic_cast<TransferMetadataStore*>(r.metadata.get());
            if (!store) throw failure(c, MaintenanceError::InternalError);
            auto fs = value(c, makeInstanceTransferFiles(lease, keys_));
            auto inspect = value(c, infrastructure::storage::makeLocalMaintenanceFileStore(keys_));
            auto loader = value(c, infrastructure::config::makeTomlContentConfigurationLoader());
            auto config = value(c, loader->load(lease));
            UploadService service(*store, *r.clock, *r.transferIds, *r.nodeIds, *r.contentIds, config.transferPolicy, config.uploads);
            auto u = value(c, service.read(p.id));
            {
                auto* deletion = dynamic_cast<AccountDeletionStore*>(store);
                if (!deletion) throw failure(c, MaintenanceError::InternalError);
                auto view = value(c, deletion->beginDeletionRead());
                auto owner = value(c, view->deletions().lifecycle(u.userId));
                if (!owner || (*owner != AccountLifecycle::Registered && !isTerminal(u.state) && !u.cancelRequested))
                    throw failure(c, MaintenanceError::IntegrityError);
            }
            if (u.generation.value() < p.generation.value()) throw failure(c, MaintenanceError::StalePlan);
            auto request = RequestId::parse(u.id.toString()).value();
            auto observe = [&](MaintenanceFileKey key, InspectionMode mode) { return take(inspect->observe(c, lease, key, mode)); };
            auto& content = dynamic_cast<ContentTransfer&>(*fs);
            auto verified = [&](MaintenanceFileKey key) {
                auto object = std::get_if<BlobId>(&key);
                auto location = object ? TransferFileKey{ ObjectFile{ *object } } : TransferFileKey{ TemporaryFile{ u.id } };
                const bool sealing = u.state == UploadState::Verifying;
                auto handle = file(c, content.openFor(location, sealing ? ContentAccess::Verify : ContentAccess::Read));
                auto digest = readPrefix(c, content, *handle, u.durableOffset);
                if (u.actualSha256 && digest != *u.actualSha256) throw failure(c, MaintenanceError::IntegrityError);
                check(c, MaintenanceStage::Recover);
                if (sealing && (!u.original.expectedSha256 || digest == *u.original.expectedSha256)) {
                    effects = true;
                    file(c, content.seal(*handle, digest));
                }
                return digest;
            };
            // 与在线恢复共用UploadService的generation/预留/发布事务，不开周期扫描或清理其他上传。
            if (u.state == UploadState::Committing) {
                auto temp = observe(u.id, InspectionMode::Quick), object = observe(*u.pendingBlobId, InspectionMode::Quick);
                if (bool(temp) == bool(object)) throw failure(c, MaintenanceError::IntegrityError);
                if (u.cancelRequested && !object) {
                    effects = true;
                    u = value(c, service.terminate(u.id, u.generation, UploadState::Cancelled, TransferFailure::UserDisabled, request));
                } else {
                    verified(object ? MaintenanceFileKey{ *u.pendingBlobId } : MaintenanceFileKey{ u.id });
                    check(c, MaintenanceStage::Recover);
                    effects = true;
                    if (object)
                        file(c, fs->syncPublication(u.id, *u.pendingBlobId));
                    else
                        file(c, fs->publish(u.id, *u.pendingBlobId));
                    u = value(c, service.markObject(u.id, u.generation));
                    if (u.cancelRequested)
                        u = value(c, service.terminate(u.id, u.generation, UploadState::Cancelled, TransferFailure::UserDisabled, request));
                    else {
                        auto committed = service.commitPublish(u.id, u.generation, request);
                        if (!committed) {
                            const auto code = committed.error().code;
                            if (code != ErrorCode::NameConflict && code != ErrorCode::NotFound &&
                                code != ErrorCode::ParentNotDirectory && code != ErrorCode::DepthLimitExceeded)
                                value(c, std::move(committed));
                            const auto reason = code == ErrorCode::NameConflict ? TransferFailure::NameConflict : code == ErrorCode::NotFound         ? TransferFailure::NotFound
                                                                                                              : code == ErrorCode::ParentNotDirectory ? TransferFailure::ParentNotDirectory
                                                                                                                                                      : TransferFailure::DepthLimitExceeded;
                            u = value(c, service.publicationConflict(u.id, u.generation, reason));
                        } else
                            u = std::move(committed).value();
                    }
                }
            } else if (static_cast<int>(u.state) < 5 && (u.cancelRequested || u.expiresAt <= r.clock->now())) {
                effects = true;
                u = value(c, service.terminate(
                                 u.id, u.generation, u.cancelRequested ? UploadState::Cancelled : UploadState::Expired,
                                 u.cancelRequested ? TransferFailure::UserDisabled : TransferFailure::UploadExpired,
                                 request));
            }
            if (u.cleanupPending) {
                check(c, MaintenanceStage::Recover);
                effects = true;
                file(c, fs->removeAndSync(u.location == StagingLocation::Object ? TransferFileKey{ ObjectFile{ *u.pendingBlobId } } : TransferFileKey{ TemporaryFile{ u.id } }));
                value(c, service.confirmCleanup(u.id, u.generation));
                return {};
            }
            if (static_cast<int>(u.state) >= 5) return {};
            if (u.state == UploadState::Ready) {
                verified(u.location == StagingLocation::Object ? MaintenanceFileKey{ *u.pendingBlobId } : MaintenanceFileKey{ u.id });
                return {};
            }
            if (u.state == UploadState::Verifying) {
                const auto sha = verified(u.id);
                check(c, MaintenanceStage::Recover);
                effects = true;
                u = value(c, service.recordVerification(u.id, u.generation, sha, request));
                if (u.cleanupPending) {
                    file(c, fs->removeAndSync(TemporaryFile{ u.id }));
                    value(c, service.confirmCleanup(u.id, u.generation));
                }
                return {};
            }
            auto observed = observe(u.id, InspectionMode::Quick);
            if (!observed) {
                if (u.state != UploadState::Creating) throw failure(c, MaintenanceError::IntegrityError);
                effects = true;
                auto created = file(c, fs->create(u.id));
            }
            auto opened = file(c, content.openFor(TemporaryFile{ u.id }, ContentAccess::Recover));
            readPrefix(c, content, *opened, u.durableOffset);
            check(c, MaintenanceStage::Recover);
            effects = true;
            file(c, fs->truncateAndSync(*opened, u.durableOffset));
            opened.reset();
            if (u.state == UploadState::Creating) value(c, service.opened(u.id, u.generation));
            return {};
        } catch (MaintenanceFailure e) {
            if (effects && e.outcome == MaintenanceOutcome::NotStarted) e.outcome = MaintenanceOutcome::Confirmed;
            return e;
        }
    }

    /// 处理已标记删除对象的磁盘部分，最终账目另行确认。
    MaintenanceResult<void> remove(const MaintenanceContext& c, const InstanceLease& lease, const ResumeDeletingBlob& p) override {
        try {
            check(c, MaintenanceStage::Recover);
            auto r = value(c, makeInstanceMetadataResources(lease, keys_));
            auto* store = dynamic_cast<DriveMetadataStore*>(r.metadata.get());
            if (!store) throw failure(c, MaintenanceError::InternalError);
            {
                auto read = value(c, store->beginDriveRead());
                auto b = value(c, read->blobLifecycle().record(p.id));
                if (!b || b->state != BlobState::Deleting || b->revision != p.revision ||
                    value(c, read->blobs().hasNodeReference(p.id)) || value(c, read->blobs().hasUploadReference(p.id)))
                    throw failure(c, MaintenanceError::StalePlan);
            }
            auto fs = value(c, makeInstanceTransferFiles(lease, keys_));
            file(c, fs->removeAndSync(ObjectFile{ p.id }));
            return {};
        } catch (const MaintenanceFailure& e) {
            return e;
        }
    }

    /// 复核删除责任对应的修订号，再结束元数据中的回收记录。
    MaintenanceResult<void> finalize(const MaintenanceContext& c, const InstanceLease& lease, const ResumeDeletingBlob& p) override {
        try {
            check(c, MaintenanceStage::Recover);
            auto r = value(c, makeInstanceMetadataResources(lease, keys_));
            auto* store = dynamic_cast<DriveMetadataStore*>(r.metadata.get());
            if (!store) throw failure(c, MaintenanceError::InternalError);
            {
                auto read = value(c, store->beginDriveRead());
                auto b = value(c, read->blobLifecycle().record(p.id));
                if (!b) return {};
                if (b->state != BlobState::Deleting || b->revision != p.revision) throw failure(c, MaintenanceError::StalePlan);
            }
            auto files = value(c, infrastructure::storage::makeLocalMaintenanceFileStore(keys_));
            if (take(files->observe(c, lease, p.id, InspectionMode::Quick))) throw failure(c, MaintenanceError::IntegrityError);
            MaintenanceService service(*store, *r.clock);
            value(c, service.finalize(p.id, p.revision, RequestId::parse(c.operationId.toString()).value()));
            return {};
        } catch (const MaintenanceFailure& e) {
            return e;
        }
    }
};
}  // namespace
std::unique_ptr<MaintenanceRecovery> makeOfflineMaintenanceRecovery(const ContentProtection& keys) {
    return std::make_unique<Recovery>(keys);
}
InspectionTools makeInspectionTools(const ContentProtection& keys) {
    return {
        [&keys](ContentReader& capture) { return infrastructure::storage::makeLocalMaintenanceFileStore(keys, &capture); },
        [](const MaintenanceContext& c, ContentReader& reader, const ContentCheckpoint& point) -> Result<Sha256> {
            auto layout = contentLayout(point);
            if (!layout) return layout.error();
            crypto_hash_sha256_state state;
            if (crypto_hash_sha256_init(&state)) return ErrorCode::InternalError;
            for (std::int64_t first = 0; first < layout.value().versions;) {
                check(c);
                const auto count = std::min<std::int64_t>(128, layout.value().versions - first);
                const VersionRange range{ first, static_cast<std::size_t>(count) };
                auto page = reader.versions(point.content.id, range);
                if (!page || !validateVersions(point.content, range, page.value())) return ErrorCode::IntegrityError;
                for (const auto& version : page.value().versions)
                    if (crypto_hash_sha256_update(&state, version.data(), version.size())) return ErrorCode::InternalError;
                first += count;
            }
            std::array<std::uint8_t, 32> digest{};
            if (crypto_hash_sha256_final(&state, digest.data())) return ErrorCode::InternalError;
            return Sha256(digest);
        },
        infrastructure::storage::contentTailPostcondition
    };
}
}  // namespace anof::runtime
