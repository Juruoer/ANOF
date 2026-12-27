#include <anof/application/maintenance/Backup.h>
#include <anof/application/maintenance/Initialization.h>
#include <anof/application/maintenance/PrepareInstance.h>
#include <anof/application/maintenance/internal/FsckSupport.h>
#include <anof/build/Version.h>
namespace anof {
using namespace maintenance;
BackupService::BackupService(OfflineInstanceAccess& a, MetadataInspection& i, MetadataSnapshot& s, MaintenanceFileStore& f,
                             InstanceConfigurationLoader& config, MaintenanceIdGenerator& ids, Clock& clock, FsckService& fsck)
    : access_(a), inspection_(i), snapshot_(s), files_(f), configuration_(config), ids_(ids), clock_(clock), fsck_(fsck) {}
MaintenanceResult<BackupResult> BackupService::backup(const MaintenanceContext& c, MaintenanceSource& source, const BackupRequest& request) {
    std::optional<std::filesystem::path> artifact;
    try {
        check(c, MaintenanceStage::Validate);
        auto& lease = source.lease;
        if (!lease || lease->root() != request.root) throw failure(c, MaintenanceError::InvalidArgument);
        auto destination = source.lockDestination(c, access_, request.output);
        artifact = destination->staging();
        auto loadedConfig = configuration_.load(*lease);
        if (!loadedConfig)
            throw failure(c,
                          loadedConfig.error().code == ErrorCode::InvalidArgument ? MaintenanceError::InvalidArgument
                          : loadedConfig.error().code == ErrorCode::Forbidden ||
                                  loadedConfig.error().code == ErrorCode::NotFound
                              ? MaintenanceError::UnsafePath
                              : MaintenanceError::IoError,
                          MaintenanceStage::Validate);
        auto config = std::move(loadedConfig).value();
        {
            auto captured = take(access_.captureInspection(c, *lease, request.workDirectory));
            auto reader = take(inspection_.open(c, *captured));
            pages<MaintenanceRunId>(
                c, [&](auto after) { return reader->runs(c, PageSize::from(200).value(), after); },
                [&](const MaintenanceRun& run) {
                    if (!run.completed) throw failure(c, MaintenanceError::MaintenancePending);
                });
        }
        // 在副本里丢弃活动上传和无引用对象，不在源实例上执行恢复或修复动作。
        bool quarantine = false;
        auto verified = take(fsck_.inspectHeld(c, *lease, { request.root, request.workDirectory, InspectionMode::Full, true },
                                               [&](const MaintenanceFinding& finding) -> MaintenanceResult<void> {
                                                   if (finding.code == FindingCode::QuarantinePresent) quarantine = true;
                                                   return {};
                                               }));
        if (!verified.plan || !verified.identity.instance) throw failure(c, MaintenanceError::CheckIncomplete);
        for (const auto& action : verified.plan->actions) {
            if (!std::holds_alternative<ResumeUpload>(action.payload) &&
                !std::holds_alternative<ResumeDeletingBlob>(action.payload) &&
                !std::holds_alternative<TruncateUnconfirmedTail>(action.payload))
                throw failure(c, MaintenanceError::IntegrityError);
        }
        if (quarantine && !request.excludeQuarantine) throw failure(c, MaintenanceError::QuarantinePresent);
        // 已有UNAVAILABLE即使未引用也不可通过归一化丢弃。
        auto capture = take(access_.captureInspection(c, *lease, request.workDirectory));
        auto reader = take(inspection_.open(c, *capture));
        pages<BlobId>(
            c, [&](auto after) { return reader->objects(c, PageSize::from(200).value(), after); },
            [&](const InspectedObject& o) {
                if (o.record.state == BlobState::Unavailable) throw failure(c, MaintenanceError::IntegrityError);
            });
        take(snapshot_.exportConsistent(c, *lease, *destination));
        auto exclusions = take(snapshot_.normalizeBackup(c, *destination));
        auto& contents = dynamic_cast<ContentReader&>(*reader);
        auto store = checked(c, fsck_.tools_.captureFiles(contents));
        auto& copier = dynamic_cast<ContentMaintenance&>(*store);
        const auto binding = checked(c, contents.contentBinding());
        ContentIndexValidator validator(binding);
        ByteCount physical, versions;
        pages<BlobId>(c, [&](auto after) { return reader->objects(c, PageSize::from(200).value(), after); }, [&](const InspectedObject& o) {
                if (!o.nodeReference) return;
                check(c, MaintenanceStage::Copy);
                const auto& blob = o.record.content;
                auto point = checked(c, contents.checkpoint(blob.id));
                auto observed = take(store->observe(c, *lease, blob.id, InspectionMode::Quick));
                if (!observed) throw failure(c, MaintenanceError::IntegrityError);
                auto entry = take(copier.copyContent(c, *lease, *destination, blob, point, observed->evidence));
                if (!validator.append(entry)) throw failure(c, MaintenanceError::IntegrityError);
                auto cost = checked(c, contentCharge(blob.format, blob.size));
                physical = checked(c, physical.add(entry.stored.size.value()));
                versions = checked(c, versions.add(cost.index.value()));
                take(copier.appendContentIndex(c, *destination, {entry})); });
        // 结束副本上的读取并释放检查资源，再验证最终数据库和清单，避免把尚在使用的副本当作成品。
        store.reset();
        reader.reset();
        capture.reset();
        auto index = take(files_.finishObjectIndex(c, *destination));
        auto configDigest = take(files_.writeConfiguration(c, *destination, config));
        auto database = take(snapshot_.verifyBackup(c, *destination));
        BackupManifest manifest{ kBackupFormat,
                                 "sqlite",
                                 build::version,
                                 InitializationIdentity::schemaVersion,
                                 InitializationIdentity::formatVersion,
                                 checked(c, ids_.nextBackup()),
                                 *verified.identity.instance,
                                 clock_.now(),
                                 database,
                                 configDigest,
                                 index,
                                 exclusions,
                                 binding,
                                 physical,
                                 versions };
        if (!validator.finish(manifest)) throw failure(c, MaintenanceError::IntegrityError);
        take(files_.sealBackup(c, *destination, manifest));
        take(files_.publish(c, *destination));
        return BackupResult{ std::move(manifest), request.output };
    } catch (MaintenanceFailure e) {
        if (!e.artifact) e.artifact = artifact;
        return e;
    } catch (...) {
        auto e = failure(c, MaintenanceError::InternalError);
        if (artifact) e.outcome = MaintenanceOutcome::Unknown;
        e.artifact = artifact;
        return e;
    }
}
MaintenanceResult<RestoreResult> BackupService::restore(const MaintenanceContext& c, const RestoreRequest& request) {
    std::optional<std::filesystem::path> artifact;
    try {
        check(c, MaintenanceStage::Validate);
        if (!validateInstanceConfiguration(request.configuration) ||
            !validateContentConfiguration(request.configuration.content, request.root) ||
            !validateContentConfiguration(request.configuration.content, request.backup))
            throw failure(c, MaintenanceError::InvalidArgument, MaintenanceStage::Validate);
        auto source = take(files_.openBackup(c, request.backup));
        const auto& manifest = source->manifest();
        if (!validateContentManifest(manifest) || manifest.content.format != request.configuration.content.format)
            throw failure(c, MaintenanceError::IntegrityError, MaintenanceStage::Verify);
        ContentIndexValidator validator(manifest.content);
        auto& content = dynamic_cast<ContentMaintenance&>(files_);
        pages<BlobId>(c, [&](auto after) { return content.contentPage(c, *source, PageSize::from(200).value(), after); }, [&](const BackupContent& entry) {
                if (!validator.append(entry)) throw failure(c, MaintenanceError::IntegrityError); });
        if (!validator.finish(manifest)) throw failure(c, MaintenanceError::IntegrityError, MaintenanceStage::Verify);
        // 先核对完整索引，再创建恢复暂存区。所有修改在暂存区完成，最后才发布到请求路径。
        auto destination = take(access_.acquireDestination(c, request.backup, request.root));
        artifact = destination->staging();
        const auto instance = source->manifest().instance;
        take(files_.copyBackup(c, *source, *destination));
        take(files_.writeConfiguration(c, *destination, request.configuration));
        take(snapshot_.prepareRestore(c, *destination, instance));
        take(files_.sealRestoredInstance(c, *destination, instance));
        take(files_.publish(c, *destination));
        return RestoreResult{ instance, request.root };
    } catch (MaintenanceFailure e) {
        if (!e.artifact) e.artifact = artifact;
        return e;
    } catch (...) {
        auto e = failure(c, MaintenanceError::InternalError);
        e.artifact = artifact;
        e.outcome = MaintenanceOutcome::Unknown;
        return e;
    }
}
}  // namespace anof
