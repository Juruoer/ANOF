#include <anof/application/maintenance/Initialization.h>
#include <anof/application/maintenance/internal/FsckSupport.h>
#include <anof/domain/transfer/TransferPolicy.h>

#include <algorithm>
namespace anof {
using namespace maintenance;
namespace {
// 已改名但尚未发布的对象仍由上传持有。只在这一次检查中按上传读取捕获副本。
class PendingObjectReader final : public ContentReader {
public:
    PendingObjectReader(ContentReader& reader, BlobId object, UploadId upload)
        : reader_(reader), object_(object), upload_(upload) {}
    Result<ContentBinding> contentBinding() override { return reader_.contentBinding(); }
    Result<ContentCheckpoint> checkpoint(UploadId id) override { return reader_.checkpoint(id); }
    Result<ContentCheckpoint> checkpoint(BlobId id) override {
        return id == object_ ? reader_.checkpoint(upload_) : reader_.checkpoint(id);
    }
    Result<VersionWindow> versions(ContentId id, VersionRange range) override { return reader_.versions(id, range); }
    Result<ByteCount> unwrittenPhysicalBytes() override { return reader_.unwrittenPhysicalBytes(); }

private:
    ContentReader& reader_;
    BlobId object_;
    UploadId upload_;
};
}  // namespace
FsckService::FsckService(OfflineInstanceAccess& a, MetadataInspection& i, MaintenanceFileStore& f, MetadataRepair& r,
                         MaintenanceRecovery& recovery, MaintenanceDigest& digest, MaintenanceIdGenerator& ids, Clock& clock, InspectionTools tools)
    : access_(a), inspection_(i), files_(f), repair_(r), recovery_(recovery), digest_(digest), ids_(ids), clock_(clock), tools_(std::move(tools)) {}
MaintenanceResult<FsckResult> FsckService::inspect(const MaintenanceContext& c, const FsckRequest& request, const FindingSink& sink) {
    try {
        check(c);
        if (request.mode != InspectionMode::Quick && request.mode != InspectionMode::Full) throw failure(c, MaintenanceError::InvalidArgument);
        auto lease = take(access_.acquireExisting(c, request.root));
        return inspectHeld(c, *lease, request, sink);
    } catch (const MaintenanceFailure& e) {
        return e;
    } catch (const std::exception&) {
        return failure(c, MaintenanceError::InternalError);
    }
}
MaintenanceResult<FsckResult> FsckService::inspectHeld(const MaintenanceContext& c, const InstanceLease& lease,
                                                       const FsckRequest& request, const FindingSink& sink) {
    try {
        check(c);
        if (lease.root() != request.root || (request.mode != InspectionMode::Quick && request.mode != InspectionMode::Full))
            throw failure(c, MaintenanceError::InvalidArgument);
        auto capture = take(access_.captureInspection(c, lease, request.workDirectory));
        auto reader = take(inspection_.open(c, *capture));
        auto identity = take(reader->identity(c));
        MaintenanceReport report;
        std::size_t details = 0, actionBytes = 0;
        bool safePlan = true, accountingMismatch = false, pending = false;
        std::vector<MaintenanceAction> actions;
        auto emit = [&](MaintenanceFinding f) {
            check(c);
            auto& n = f.severity == FindingSeverity::Error ? report.errors : f.severity == FindingSeverity::Warning ? report.warnings
                                                                                                                    : report.info;
            n = checked(c, n.add(1));
            if (details < kMaintenanceFindingLimit) {
                if (sink) take(sink(f));
                ++details;
            } else {
                report.detailsTruncated = true;
                report.complete = false;
            }
        };
        auto finding = [&](FindingCode code, const MaintenanceFileKey& key, bool repairable = false) {
            auto resource = std::holds_alternative<BlobId>(key)     ? MaintenanceResource::Blob
                            : std::holds_alternative<UploadId>(key) ? MaintenanceResource::Upload
                                                                    : MaintenanceResource::Quarantine;
            auto id = std::visit([](auto value) { return MaintenanceResourceId::parse(value.toString()).value(); }, key);
            emit({ code, FindingSeverity::Error, resource, id, key, repairable });
        };
        auto add = [&](MaintenanceActionPayload payload) {
            if (!request.plan) return;
            auto encoded = maintenanceActionBytes(payload);
            if (actions.size() >= kMaintenanceActionLimit || actionBytes + encoded.size() + 160 > kMaintenancePlanBytes - 1024) {
                report.complete = false;
                report.detailsTruncated = true;
                return;
            }
            actionBytes += encoded.size() + 160;
            const auto* tail = std::get_if<TruncateUnconfirmedTail>(&payload);
            auto post = checked(c, tail ? tools_.tailPostcondition(*tail) : digest_.digest(encoded));
            actions.push_back({ checked(c, ids_.nextAction()), std::move(payload), post });
        };
        pages<InspectionPosition>(c, [&](auto after) { return reader->findings(c, PageSize::from(200).value(), after); }, [&](auto f) {
            accountingMismatch|=f.code==FindingCode::AccountingMismatch;
            pending|=f.code==FindingCode::MaintenancePending;
            if(f.code!=FindingCode::AccountingMismatch&&f.code!=FindingCode::QuarantinePresent&&f.code!=FindingCode::MaintenancePending)safePlan=false;
            f.repairable=f.code==FindingCode::AccountingMismatch;
            emit(f); });
        auto initial = take(reader->summary(c));
        report.content = initial.content;
        report.info = initial.info;
        report.warnings = initial.warnings;
        report.errors = initial.errors;
        report.complete &= initial.complete;
        report.detailsTruncated |= initial.detailsTruncated;
        // 无法解释结构时仍返回已有诊断，不通过普通业务opener重新开源库。
        if (initial.complete && safePlan) {
            auto* contents = dynamic_cast<ContentReader*>(reader.get());
            if (!contents || !identity.content || !(*identity.content == report.content))
                throw failure(c, MaintenanceError::IntegrityError);
            auto captured = checked(c, tools_.captureFiles(*contents));
            auto& verifier = dynamic_cast<ContentMaintenance&>(*captured);
            auto account = take(reader->accounting(c));
            if (accountingMismatch && account.complete && account.provenLedger)
                add(RecomputeAccounting{ *account.provenLedger });
            else if (accountingMismatch)
                safePlan = false;
            auto observe = [&](const MaintenanceFileKey& key, InspectionMode mode) { return take(captured->observe(c, lease, key, mode)); };
            auto object = [&](BlobId id) -> std::optional<InspectedObject> {
                auto page = take(reader->objects(c, PageSize::from(1).value(), before(id)));
                if (!page.items.empty() && page.items.front().record.content.id == id) return page.items.front();
                return {};
            };
            auto upload = [&](UploadId id) -> std::optional<Upload> {
                auto page = take(reader->uploads(c, PageSize::from(1).value(), before(id)));
                if (!page.items.empty() && page.items.front().id == id) return page.items.front();
                return {};
            };
            auto quarantine = [&](QuarantineId id) -> std::optional<QuarantineEntry> {
                auto page = take(reader->quarantine(c, PageSize::from(1).value(), before(id)));
                if (!page.items.empty() && page.items.front().id == id) return page.items.front();
                return {};
            };
            pages<BlobId>(c, [&](auto after) { return reader->objects(c, PageSize::from(200).value(), after); }, [&](const InspectedObject& row) {
                const auto& b=row.record;
                if(b.state==BlobState::Deleting) {
                    if(row.nodeReference||row.uploadReference) {finding(FindingCode::UploadStateInconsistent,b.content.id);safePlan=false;return;}
                    finding(FindingCode::MaintenancePending,b.content.id,true);
                    add(ResumeDeletingBlob{
                        b.content.id, b.revision,
                        checked(c, digest_.digest(b.content.id.toString() + ":" + std::to_string(b.revision.value()) +
                                                  ":" + std::to_string(b.chargedBytes.value()))) });
                    return;
                }
                const bool encrypted = b.content.format != ContentFormat::Plain;
                auto file = observe(b.content.id, encrypted ? InspectionMode::Quick : request.mode);
                auto point = checked(c, contents->checkpoint(b.content.id));
                const auto cost = checked(c, contentCharge(b.content.format, b.content.size));
                if (point.content.id != b.content.contentId || point.seal != b.content.sha256 ||
                    point.content.format != report.content.format || point.content.length != b.content.size)
                    throw failure(c, MaintenanceError::IntegrityError);
                if (encrypted && file && file->evidence.size == cost.file) {
                    auto inspected = verifier.inspectContent(c, lease, ObjectFile{b.content.id}, point, request.mode);
                    if (!inspected) {
                        check(c);
                        finding(FindingCode::ObjectHashMismatch, b.content.id);
                        safePlan = false;
                        return;
                    }
                    if (!same(inspected.value().main, file->evidence)) throw failure(c, MaintenanceError::StalePlan);
                    if (request.mode == InspectionMode::Full) file->sha256 = b.content.sha256;
                }
                std::optional<UnavailableEvidence> damage;
                if(!file)damage=UnavailableEvidence{UnavailableReason::Missing,{},{}};
                else if(file->evidence.size != cost.file)damage=UnavailableEvidence{UnavailableReason::Length,file->evidence,{}};
                else if (request.mode == InspectionMode::Full && file->sha256 != b.content.sha256)
                    damage = UnavailableEvidence{ UnavailableReason::Hash, file->evidence, file->sha256 };
                if(damage) {
                    finding(damage->reason == UnavailableReason::Missing  ? FindingCode::ObjectMissing
                            : damage->reason == UnavailableReason::Length ? FindingCode::ObjectLengthMismatch
                                                                          : FindingCode::ObjectHashMismatch,
                            b.content.id, true);
                    auto payload=MarkBlobUnavailable{b.content.id,b.revision,*damage};
                    if (b.state != BlobState::Unavailable || !b.unavailable ||
                        maintenanceActionBytes(payload) !=
                            maintenanceActionBytes(MarkBlobUnavailable{ b.content.id, b.revision, *b.unavailable }))
                        add(payload);
                } else if (b.state == BlobState::Unavailable) {
                    finding(FindingCode::MaintenancePending,b.content.id,request.mode==InspectionMode::Full);
                    if(request.mode==InspectionMode::Full&&file)add(VerifyRestoredBlob{b.content.id,b.revision,file->evidence,*file->sha256});
                } });
            pages<UploadId>(c, [&](auto after) { return reader->uploads(c, PageSize::from(200).value(), after); }, [&](const Upload& u) {
                if (!validateUpload(u)) {
                    finding(FindingCode::UploadStateInconsistent, u.id);
                    safePlan = false;
                    return;
                }
                if (isTerminal(u.state) && !u.cleanupPending) return;
                if (!u.cleanupPending && !u.cancelRequested) {
                    auto point = checked(c, contents->checkpoint(u.id));
                    if (point.confirmed != u.durableOffset || point.content.length != u.original.length ||
                        point.content.format != report.content.format) throw failure(c, MaintenanceError::IntegrityError);
                    auto temp = observe(u.id, InspectionMode::Quick);
                    auto objectFile = u.pendingBlobId ? observe(*u.pendingBlobId, InspectionMode::Quick) : std::nullopt;
                    if ((temp && objectFile) || (!temp && !objectFile && u.state != UploadState::Creating) ||
                        (objectFile && u.state != UploadState::Committing && u.location != StagingLocation::Object) ||
                        (u.location == StagingLocation::Object && !objectFile)) {
                        finding(FindingCode::UploadStateInconsistent, u.id);
                        safePlan = false;
                        return;
                    }
                    if (temp || objectFile) {
                        auto key = objectFile ? TransferFileKey{ObjectFile{*u.pendingBlobId}} : TransferFileKey{TemporaryFile{u.id}};
                        auto observed = [&] {
                            if (!objectFile) return verifier.inspectContent(c, lease, key, point, request.mode);
                            PendingObjectReader pendingObject(*contents, *u.pendingBlobId, u.id);
                            auto store = checked(c, tools_.captureFiles(pendingObject));
                            return dynamic_cast<ContentMaintenance&>(*store).inspectContent(c, lease, key, point, request.mode);
                        }();
                        if (!observed) {
                            check(c);
                            finding(FindingCode::UploadStateInconsistent, u.id);
                            safePlan = false;
                            return;
                        }
                        if (u.state == UploadState::Open) {
                            const auto& evidence = observed.value();
                            const auto layout = checked(c, contentLayout(point));
                            if (evidence.main.size != layout.mainBytes ||
                                (point.slot != TailSlot::A && evidence.slotA) ||
                                (point.slot != TailSlot::B && evidence.slotB)) {
                                finding(FindingCode::UploadStateInconsistent, u.id, true);
                                if (request.plan) {
                                    auto full = take(verifier.inspectContent(c, lease, key, point, InspectionMode::Full));
                                    auto digest = tools_.versionDigest(c, *contents, point);
                                    check(c);
                                    add(TruncateUnconfirmedTail{u.id, u.generation, u.durableOffset, full.main,
                                                                point, checked(c, digest), full.slotA, full.slotB});
                                }
                            }
                            return;
                        }
                        if (u.state == UploadState::Ready) return;
                    }
                }
                finding(FindingCode::MaintenancePending,u.id,true);
                auto proof = checked(c, digest_.digest(u.id.toString() + ":" + std::to_string(u.generation.value()) +
                                                       ":" + std::to_string(static_cast<int>(u.state)) + ":" +
                                                       std::to_string(u.durableOffset.value())));
                add(ResumeUpload{u.id,u.generation,proof}); });
            pages<QuarantineId>(
                c, [&](auto after) { return reader->quarantine(c, PageSize::from(200).value(), after); },
                [&](const QuarantineEntry& q) {
                    auto f = observe(q.id, request.mode);
                    if (q.state != QuarantineState::Held || !f || !same(f->evidence, q.evidence) ||
                        (request.mode == InspectionMode::Full && f->sha256 != q.sha256)) {
                        finding(FindingCode::UnsafeEntry, q.id);
                        safePlan = false;
                    }
                });
            auto inventory = take(captured->inventory(c, lease, InspectionMode::Quick));
            std::size_t count = 0;
            for (;;) {
                check(c);
                auto page = take(inventory->next(c, PageSize::from(200).value()));
                if (page.empty()) break;
                if (page.size() > 200) throw failure(c, MaintenanceError::CheckIncomplete);
                for (const auto& item : page) {
                    const auto* observed = std::get_if<MaintenanceFileObservation>(&item);
                    if ((!observed || !std::holds_alternative<UploadId>(observed->key)) && ++count > 100000)
                        throw failure(c, MaintenanceError::CheckIncomplete);
                    if (const auto* f = std::get_if<MaintenanceFinding>(&item)) {
                        emit(*f);
                        safePlan = false;
                        continue;
                    }
                    const auto& f = std::get<MaintenanceFileObservation>(item);
                    bool owned = false;
                    if (const auto* id = std::get_if<QuarantineId>(&f.key)) {
                        if (!quarantine(*id)) {
                            finding(FindingCode::UnsafeEntry, f.key);
                            safePlan = false;
                        }
                        continue;
                    }
                    if (const auto* id = std::get_if<BlobId>(&f.key)) {
                        owned = bool(object(*id));
                        if (!owned)
                            pages<UploadId>(
                                c, [&](auto after) { return reader->uploads(c, PageSize::from(200).value(), after); },
                                [&](const Upload& u) {
                                    if (u.pendingBlobId && *u.pendingBlobId == *id) owned = true;
                                });
                    } else
                        owned = bool(upload(std::get<UploadId>(f.key)));
                    // 即使隔离已移动，源键仍有持久责任，不能再次产生新的孤儿计划。
                    pages<QuarantineId>(
                        c, [&](auto after) { return reader->quarantine(c, PageSize::from(200).value(), after); },
                        [&](const QuarantineEntry& q) {
                            if (std::visit([](auto id) -> MaintenanceFileKey { return id; }, q.source) == f.key)
                                owned = true;
                        });
                    if (!owned) {
                        finding(FindingCode::OrphanObject, f.key, true);
                        if (request.plan) {
                            auto full = observe(f.key, InspectionMode::Full);
                            if (!full || !same(full->evidence, f.evidence) || !full->sha256) throw failure(c, MaintenanceError::StalePlan);
                            auto source = std::holds_alternative<BlobId>(f.key)
                                              ? std::variant<BlobId, UploadId>{ std::get<BlobId>(f.key) }
                                              : std::variant<BlobId, UploadId>{ std::get<UploadId>(f.key) };
                            add(QuarantineOrphan{ source, checked(c, ids_.nextQuarantine()), f.evidence, *full->sha256 });
                        }
                    }
                }
            }
        }
        auto finalSummary = take(reader->summary(c));
        report.complete &= finalSummary.complete;
        report.detailsTruncated |= finalSummary.detailsTruncated;
        reader.reset();
        // 检查可能跨越多页和多次文件读取，生成计划前还要确认来源与开始时一致。
        auto after = take(access_.captureInspection(c, lease, request.workDirectory));
        if (!same(capture->fingerprint(), after->fingerprint())) throw failure(c, MaintenanceError::StalePlan);
        FsckResult result{ identity, capture->fingerprint(), report, {} };
        if (request.plan && safePlan && !pending && report.status() != MaintenanceReportStatus::Incomplete &&
            identity.instance && identity.schemaVersion == InitializationIdentity::schemaVersion &&
            identity.formatVersion == InitializationIdentity::formatVersion) {
            auto order = [](const MaintenanceAction& a) {
                return std::to_string(a.payload.index()) + std::visit([](const auto& p) -> std::string {
                           using T = std::decay_t<decltype(p)>;
                           if constexpr (std::is_same_v<T, RecomputeAccounting>)
                               return "";
                           else if constexpr (std::is_same_v<T, QuarantineOrphan>)
                               return std::to_string(p.source.index()) + std::visit([](auto id) { return id.toString(); }, p.source);
                           else
                               return p.id.toString();
                       },
                                                                      a.payload);
            };
            std::sort(actions.begin(), actions.end(), [&](const auto& a, const auto& b) { return order(a) < order(b); });
            result.plan = MaintenancePlan{ checked(c, ids_.nextPlan()),
                                           *identity.instance,
                                           InitializationIdentity::schemaVersion,
                                           InitializationIdentity::formatVersion,
                                           kMaintenancePlanFormat,
                                           result.source,
                                           request.mode,
                                           report,
                                           std::move(actions),
                                           {} };
            auto proofReader = take(inspection_.open(c, *capture));
            auto proofFiles = checked(c, tools_.captureFiles(dynamic_cast<ContentReader&>(*proofReader)));
            result.plan->continuation = continuation(c, *proofReader, *proofFiles, lease, digest_, *result.plan, capture->configurationFingerprint());
            if (!validateMaintenancePlan(*result.plan) ||
                maintenancePlanBytes(*result.plan).size() > kMaintenancePlanBytes)
                throw failure(c, MaintenanceError::InvalidPlan, MaintenanceStage::Plan);
        }
        return result;
    } catch (const MaintenanceFailure& e) {
        return e;
    } catch (const std::exception&) {
        return failure(c, MaintenanceError::InternalError);
    }
}
}  // namespace anof
