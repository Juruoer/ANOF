#include <anof/application/browse/BrowseService.h>
#include <anof/application/ports/DriveMetadataStore.h>
#include <anof/application/ports/HistoryDeletion.h>
#include <anof/application/ports/UploadCapacityRepository.h>
#include <anof/application/transfer/PolicyService.h>
#include <anof/application/transfer/TransferRecovery.h>
#include <anof/application/transfer/UploadService.h>
#include <anof/domain/drive/DirectoryPolicy.h>

#include <cstdio>
#include <cstdlib>

namespace anof {
namespace {
// 仅按需输出固定字段；不含凭据、名称、正文或数据库错误文本。
void traceFailure(const char* stage, Error error, const Upload& before, const Upload& after,
                  std::optional<UtcTime> attemptedProgress = {}) noexcept {
    const auto* enabled = std::getenv("ANOF_TRANSFER_DIAGNOSTICS");
    if (!enabled || enabled[0] != '1' || enabled[1] != '\0') return;
    const char* code = error.code == ErrorCode::IntegrityError ? "IntegrityError" : error.code == ErrorCode::CommitOutcomeUnknown ? "CommitOutcomeUnknown"
                                                                                : error.code == ErrorCode::Retryable              ? "Retryable"
                                                                                                                                  : "Other";
    try {
        const auto id = before.id.toString();
        std::fprintf(
            stderr,
            "ANOF_TRANSFER_DIAGNOSTIC upload_id=%s stage=%s error=%s error_value=%d created_us=%lld previous_progress_us=%lld attempted_progress_us=%lld terminal_us=%lld generation=%lld offset=%lld\n",
            id.c_str(), stage, code, static_cast<int>(error.code),
            static_cast<long long>(before.createdAt.time_since_epoch().count()),
            static_cast<long long>(before.lastProgressAt.time_since_epoch().count()),
            static_cast<long long>(attemptedProgress.value_or(after.lastProgressAt).time_since_epoch().count()),
            static_cast<long long>(after.terminalAt ? after.terminalAt->time_since_epoch().count() : -1),
            static_cast<long long>(before.generation.value()), static_cast<long long>(after.durableOffset.value()));
    } catch (...) {
    }  // 诊断分配失败不得替换原始业务错误。
}

/// 登记预查与最终写入都先查防重证据，避免删除后因磁盘不足或重名掩盖原键冲突。
Result<std::optional<Upload>> lookup(UploadReader& rows, UserId user, OperationId key) {
    auto* history = dynamic_cast<UploadDeletionReader*>(&rows);
    if (!history) return ErrorCode::InternalError;
    auto deleted = history->deletionByKey(user, key);
    if (!deleted) return deleted.error();
    if (deleted.value()) return ErrorCode::UploadKeyConflict;
    return rows.findByClientId(user, key);
}

/// 按标识加载上传。指定所有者时，把其他账户的任务和不存在的任务统一报为未找到。
Result<Upload> require(UploadReader& rows, UploadId id, std::optional<UserId> owner = {}) {
    auto row = rows.find(id);
    if (!row) return row.error();
    if (!row.value() || (owner && row.value()->userId != *owner)) return ErrorCode::NotFound;
    // 只有终态能被删除。内部恢复仍需按原 ID 和代次取回待清理行。
    if (owner && isTerminal(row.value()->state)) {
        auto* history = dynamic_cast<UploadDeletionReader*>(&rows);
        if (!history) return ErrorCode::InternalError;
        auto deleted = history->deletionById(*owner, id);
        if (!deleted) return deleted.error();
        if (deleted.value()) return ErrorCode::NotFound;
    }
    return std::move(*row.value());
}

/// 在当前快照内用实际时间校验会话，不沿用请求进入队列时的授权结果。
Result<Principal> authenticate(AuthorizationReader& auth, const RequestContext& ctx, Clock& clock) {
    return auth.requireActiveSession(ctx.credential, clock.now());
}

/// 后台发布没有原请求会话，须核实取消标记和账户是否仍启用。
Result<Principal> background(UserReader& users, const Upload& upload) {
    if (upload.cancelRequested) return ErrorCode::UploadTerminated;
    auto user = users.find(upload.userId);
    if (!user) return user.error();
    if (!user.value()) return ErrorCode::IntegrityError;
    if (!user.value()->enabled) return ErrorCode::UploadTerminated;
    return Principal{ user.value()->id, user.value()->role, user.value()->authEpoch };
}

/// 根据登记时的空间和上传人定位账目，公共空间还要结算个人贡献。
Result<std::vector<QuotaScope>> scopes(SpaceReader& spaces, const Upload& u) {
    auto space = spaces.find(u.original.spaceId);
    if (!space) return space.error();
    if (!space.value()) return ErrorCode::IntegrityError;
    std::vector<QuotaScope> out{ SpaceQuota{ u.original.spaceId } };
    if (space.value()->kind == SpaceKind::Public)
        out.push_back(PublicContributionQuota{ u.original.spaceId, u.userId });
    return out;
}
// 写事务接口与快照不互相转换，保持同一事务的显式仓储引用。
Result<void> target(TransferTransaction& tx, const Principal& actor, SpaceId spaceId, const UploadTarget& destination) {
    auto space = tx.spaces().find(spaceId);
    if (!space) return space.error();
    if (!space.value()) return ErrorCode::NotFound;
    auto permission = requireCreatePermission(actor, *space.value());
    if (!permission) return permission.error();
    if (!validateDirectoryName(destination.name)) return ErrorCode::InvalidName;
    // 预期目标失效用optional分类，避免仓储路径错误使事务失效后无法持久化READY错误。
    auto parent = tx.nodes().find(destination.parentId);
    if (!parent) return parent.error();
    if (!parent.value() || parent.value()->metadata.spaceId != spaceId) return ErrorCode::NotFound;
    if (!std::holds_alternative<DirectoryContent>(parent.value()->content)) return ErrorCode::ParentNotDirectory;
    auto path = tx.nodes().findActiveDirectoryPath(spaceId, destination.parentId);
    if (!path) return path.error();
    return validateDirectoryParent(*space.value(), destination.parentId, path.value());
}

/// 检查目标下是否已有同名节点，返回成功不代表为本任务保留名称。
Result<void> availableName(NodeReader& nodes, SpaceId space, const UploadTarget& target) {
    auto exists = nodes.activeNameExists(space, target.parentId, target.name);
    if (!exists) return exists.error();
    if (exists.value()) return ErrorCode::NameConflict;
    return {};
}

/// 一个上传预留一个节点，逻辑字节按原文总长计算，与已经写入的偏移无关。
QuotaDelta reservation(const Upload& u) {
    return { ByteCount::from(u.original.length.value()).value(), NodeCount::from(1).value() };
}

// 进入取消、过期或失败终态时，在原事务中归还逻辑额度和节点名额。
// 暂存文件可能仍在磁盘上，物理预留要等 confirmCleanup 另行释放。
Result<void> releaseLogicalReservation(TransferTransaction& tx, const Upload& u) {
    auto charge = scopes(tx.spaces(), u);
    if (!charge) return charge.error();
    const auto delta = reservation(u);
    for (const auto& scope : charge.value()) {
        auto released = tx.quotas().releaseReservation(scope, delta);
        if (!released) return released.error();
    }
    return tx.nodeAccounting().releaseReservation(delta.nodes);
}

/// 同时确定终态时间和最早遗忘时间，避免只填其中一项。
Result<void> finishAt(Upload& u, UtcTime now, UploadDays retention) {
    auto until = earliestForgetTime(now, retention);
    if (!until) return until.error();
    u.terminalAt = now;
    u.forgetAfter = until.value();
    return {};
}

/// 以不倒退的进度时刻刷新空闲期限，仍受登记时固定的绝对期限约束。
Result<void> progress(Upload& u, UtcTime now) {
    now = nondecreasingEventTime(now, u.createdAt, u.lastProgressAt);
    if (!u.deadline) return ErrorCode::IntegrityError;
    auto expiry = uploadExpiry(u.createdAt, now, *u.deadline);
    if (!expiry) {
        traceFailure("progress.expiry", expiry.error(), u, u, now);
        return expiry.error();
    }
    u.lastProgressAt = now;
    u.expiresAt = expiry.value();
    return {};
}

/// 按旧状态、代次和偏移更新并提交。传入请求上下文时必须同时提供时钟。
/// 只在确认提交后返回新代次，提交结果未知时由调用者重新读取任务。
Result<Upload> save(TransferTransaction& tx, const Upload& old, Upload next, const RequestContext* ctx = nullptr,
                    Clock* clock = nullptr) {
    auto generation = old.generation.add(1);
    if (!generation) return generation.error();
    next.generation = generation.value();
    auto changed = tx.uploads().replace(old.id, { old.state, old.generation, old.durableOffset }, next);
    if (!changed) {
        traceFailure("save.replace", changed.error(), old, next);
        return changed.error();
    }
    if (ctx) {
        auto valid = authenticate(tx.authorization(), *ctx, *clock);
        if (!valid) return valid.error();
    }
    auto committed = tx.commit();
    if (!committed) {
        traceFailure("save.commit", committed.error(), old, next);
        return committed.error();
    }
    return next;
}

/// 核对任务是否允许继续。已经开始提交的任务必须先查明发布结果，不能按普通空闲超时终止。
Result<void> active(const Upload& u, UtcTime now) {
    if (isTerminal(u.state))
        return u.state == UploadState::Completed ? ErrorCode::UploadStateConflict : ErrorCode::UploadTerminated;
    if (u.cancelRequested || (u.state != UploadState::Committing && u.expiresAt <= now))
        return ErrorCode::UploadTerminated;
    return {};
}

/// 将持久状态与本次解析的展示信息组合，省去内部文件位置和并发控制字段。
UploadView wire(InstanceId instance, const Upload& u, UploadPresentation presentation) {
    return { instance, u.id,
             u.clientUploadId, u.original.spaceId,
             u.target, u.original.length,
             u.durableOffset, u.original.expectedSha256,
             u.actualSha256, u.state,
             u.resultNodeId, u.createdAt,
             u.lastProgressAt, u.expiresAt,
             u.terminalAt, u.lastError, std::move(presentation), u.resultDeletedAt };
}
Result<InstanceId> instance(SettingsReader& settings) {
    auto value = settings.get();
    if (!value) return value.error();
    if (!value.value()) return ErrorCode::IntegrityError;
    return value.value()->instanceId;
}

/// 将传输事件追加到当前事务，提交由执行状态变化的调用方控制。
Result<void> audit(TransferTransaction& tx, const Upload& u, TransferEventKind kind, RequestId request, UtcTime now) {
    return tx.transferAudit().append({ kind, request, u.userId, u.id, now, u.lastError });
}
}  // namespace
Result<std::optional<Upload>> UploadService::findReplay(const RequestContext& ctx, const CreateUploadCommand& command) {
    auto read = store_.beginTransferRead();
    if (!read) return read.error();
    auto actor = authenticate(read.value()->authorization(), ctx, clock_);
    if (!actor) return actor.error();
    auto row = lookup(read.value()->uploads(), actor.value().userId, command.clientUploadId);
    if (!row) return row.error();
    if (!row.value()) return std::optional<Upload>{};
    if (!(row.value()->original == command.parameters)) return ErrorCode::UploadKeyConflict;
    const auto id = row.value()->id;
    read.value().reset();
    auto current = refresh(ctx, id);
    if (!current) return current.error();
    return std::optional<Upload>{ current.value() };
}
Result<UploadCreation> UploadService::create(const RequestContext& ctx, const CreateUploadCommand& command,
                                             ByteCount free, ByteCount margin) {
    return registerUpload(ctx, command, free, margin, true);
}
Result<UploadCreation> UploadService::registerUpload(const RequestContext& ctx, const CreateUploadCommand& command,
                                                     ByteCount free, ByteCount margin, bool allowPrune) {
    auto begun = store_.beginTransferWrite();
    if (!begun) return begun.error();
    auto& tx = *begun.value();
    auto actor = authenticate(tx.authorization(), ctx, clock_);
    if (!actor) return actor.error();
    // 预查和登记之间可能已有相同请求提交。先处理重放，再检查同名和容量，避免把自己的结果当成冲突。
    auto existing = lookup(tx.uploads(), actor.value().userId, command.clientUploadId);
    if (!existing) return existing.error();
    if (existing.value()) {
        if (!(existing.value()->original == command.parameters)) return ErrorCode::UploadKeyConflict;
        const auto existingId = existing.value()->id;
        begun.value().reset();
        auto refreshed = refresh(ctx, existingId);
        if (!refreshed) return refreshed.error();
        return UploadCreation{ refreshed.value(), false };
    }
    auto valid = target(tx, actor.value(), command.parameters.spaceId, command.parameters.target);
    if (!valid) return valid.error();
    // 这里提前报告现有重名，不预占名称。校验和传输期间其他请求仍可能先发布。
    auto name = availableName(tx.nodes(), command.parameters.spaceId, command.parameters.target);
    if (!name) return name.error();
    auto id = ids_.uploadId();
    if (!id) return id.error();
    auto now = clock_.now();
    auto deadline = makeUploadDeadline(now, uploads_.time);
    if (!deadline) return deadline.error();
    auto expiry = uploadExpiry(now, now, deadline.value());
    if (!expiry) return expiry.error();
    Upload u{ id.value(),
              actor.value().userId,
              command.clientUploadId,
              command.parameters,
              command.parameters.target,
              {},
              UploadState::Creating,
              {},
              {},
              {},
              StagingLocation::Temporary,
              {},
              now,
              now,
              expiry.value(),
              {},
              {},
              false,
              false,
              {},
              deadline.value(),
              {} };
    auto* content = dynamic_cast<ContentRepository*>(&tx);
    if (!content) return ErrorCode::InternalError;
    auto unwritten = content->unwrittenPhysicalBytes();
    if (!unwritten) return unwritten.error();
    auto* rows = dynamic_cast<UploadCapacityRepository*>(&tx.uploads());
    if (!rows) return ErrorCode::InternalError;
    auto inserted = rows->insertWithLimits(u, uploads_.capacity);
    if (!inserted) {
        const auto reason = inserted.error().code;
        if (!allowPrune || (reason != ErrorCode::UserUploadRecordLimit && reason != ErrorCode::InstanceUploadRecordLimit))
            return inserted.error();
        begun.value().reset();
        // 释放失败的登记事务后单独清一批历史。只重试一次，重新鉴权和查重，即使登记失败也保留清理结果。
        std::optional<UserId> owner;
        if (reason == ErrorCode::UserUploadRecordLimit) owner = u.userId;
        const auto order = PruneOrder::RecordsFirst;
        auto pruned = forgetTerminalUploads(store_, clock_.now(), uploads_.pruneBatch, owner, order);
        if (!pruned) return pruned.error();
        return registerUpload(ctx, command, free, margin, false);
    }
    // 逻辑额度按原文计量，物理预留必须按当前实例格式另算。
    ByteCount physical;
    {
        auto binding = content->contentBinding();
        if (!binding) return binding.error();
        auto cost = contentCharge(binding.value().format, u.original.length);
        if (!cost) return cost.error();
        physical = cost.value().reservation;
        auto contentId = contents_.contentId();
        if (!contentId) return contentId.error();
        auto registered = content->registerContent(u.id, { contentId.value(), binding.value().format, u.original.length });
        if (!registered) return registered.error();
    }
    auto capacity = requireContentCapacity(free, unwritten.value(), physical, margin);
    if (!capacity) return capacity.error();
    auto charge = scopes(tx.spaces(), u);
    if (!charge) return charge.error();
    for (const auto& scope : charge.value()) {
        auto r = tx.quotas().reserve(scope, reservation(u));
        if (!r) return r.error();
    }
    auto counted = tx.nodeAccounting().reserve(reservation(u).nodes);
    if (!counted) return counted.error();
    auto reserved = tx.storage().reserve(physical);
    if (!reserved) return reserved.error();

    auto event = audit(tx, u, TransferEventKind::Create, ctx.requestId, now);
    if (!event) return event.error();
    auto final = authenticate(tx.authorization(), ctx, clock_);
    if (!final) return final.error();
    auto committed = tx.commit();
    if (!committed) return committed.error();
    return UploadCreation{ u, true };
}
Result<Upload> UploadService::read(UploadId id) {
    auto read = store_.beginTransferRead();
    if (!read) return read.error();
    return require(read.value()->uploads(), id);
}
Result<UploadView> UploadService::view(const RequestContext& ctx, UploadId id) {
    auto* browse = dynamic_cast<BrowseMetadataStore*>(&store_);
    if (!browse) return ErrorCode::InternalError;
    BrowseService service(*browse, clock_, nodes_);
    auto result = service.execute(ctx, GetUploadHistoryCommand{ id });
    if (!result) return result.error();
    auto& h = result.value();
    return wire(h.instance, h.upload, { h.upload.original.target, std::move(h.targetPath) });
}
Result<Upload> UploadService::refresh(const RequestContext& ctx, UploadId id) {
    auto begun = store_.beginTransferWrite();
    if (!begun) return begun.error();
    auto& tx = *begun.value();
    auto actor = authenticate(tx.authorization(), ctx, clock_);
    if (!actor) return actor.error();
    auto old = require(tx.uploads(), id, actor.value().userId);
    if (!old) return old.error();
    auto u = old.value();
    if (isTerminal(u.state) || u.state == UploadState::Committing || (!u.cancelRequested && u.expiresAt > clock_.now()))
        return u;
    u.state = u.cancelRequested ? UploadState::Cancelled : UploadState::Expired;
    u.lastError = u.cancelRequested ? TransferFailure::UserDisabled : TransferFailure::UploadExpired;
    if (auto ended = finishAt(u, nondecreasingEventTime(clock_.now(), u.createdAt, u.lastProgressAt), uploads_.time.retention); !ended)
        return ended.error();
    u.cleanupPending = true;
    if (auto released = releaseLogicalReservation(tx, u); !released) return released.error();
    auto event = audit(tx, u, u.cancelRequested ? TransferEventKind::Cancel : TransferEventKind::Expire, ctx.requestId,
                       clock_.now());
    if (!event) return event.error();
    return save(tx, old.value(), u, &ctx, &clock_);
}
Result<UploadView> UploadService::get(const RequestContext& ctx, UploadId id) {
    auto refreshed = refresh(ctx, id);
    if (!refreshed) return refreshed.error();
    return view(ctx, id);
}
Result<Upload> UploadService::opened(UploadId id, UploadGeneration generation) {
    auto begun = store_.beginTransferWrite();
    if (!begun) return begun.error();
    auto& tx = *begun.value();
    auto old = require(tx.uploads(), id);
    if (!old) return old.error();
    if (old.value().generation != generation || old.value().state != UploadState::Creating) return ErrorCode::Conflict;
    auto allowed = active(old.value(), clock_.now());
    if (!allowed) return allowed.error();
    auto u = old.value();
    u.state = UploadState::Open;
    return save(tx, old.value(), u);
}
Result<UploadPatch> UploadService::preparePatch(const RequestContext& ctx, const PreparePatchCommand& command) {
    auto refreshed = refresh(ctx, command.id);
    if (!refreshed) return refreshed.error();
    auto read = store_.beginTransferRead();
    if (!read) return read.error();
    auto& r = *read.value();
    auto actor = authenticate(r.authorization(), ctx, clock_);
    if (!actor) return actor.error();
    auto u = require(r.uploads(), command.id, actor.value().userId);
    if (!u) return u.error();
    auto allowed = active(u.value(), clock_.now());
    if (!allowed) return allowed.error();
    if (u.value().state != UploadState::Open) return ErrorCode::UploadStateConflict;
    auto space = r.spaces().find(u.value().original.spaceId);
    if (!space) return space.error();
    if (!space.value()) return ErrorCode::NotFound;
    auto valid = requireCreatePermission(actor.value(), *space.value());
    if (!valid) return valid.error();
    if (command.offset != u.value().durableOffset) return ErrorCode::UploadOffsetMismatch;
    if (command.length.value() < 1 || command.length.value() > kMaxPatchBytes) return ErrorCode::InvalidArgument;
    auto end = checkedUploadEnd(u.value().original.length, command.offset, command.length);
    if (!end) return end.error();
    auto* policies = dynamic_cast<TransferPolicyReader*>(&r);
    if (!policies) return ErrorCode::InternalError;
    auto policy = readAdmission(*policies, actor.value().userId, settings_);
    if (!policy) return policy.error();
    return UploadPatch{ u.value(), end.value(), policy.value() };
}
Result<Upload> UploadService::commitPatch(const RequestContext& ctx, const UploadPatch& patch,
                                          std::optional<CommittedContentPatch>& receipt) {
    receipt.reset();
    std::optional<CommittedContentPatch> pending;
    auto begun = store_.beginTransferWrite();
    if (!begun) return begun.error();
    auto& tx = *begun.value();
    auto actor = authenticate(tx.authorization(), ctx, clock_);
    if (!actor) return actor.error();
    auto old = require(tx.uploads(), patch.upload.id, actor.value().userId);
    if (!old) return old.error();
    if (old.value().generation != patch.upload.generation || old.value().durableOffset != patch.upload.durableOffset ||
        old.value().state != UploadState::Open)
        return ErrorCode::Conflict;
    auto allowed = active(old.value(), clock_.now());
    if (!allowed) return allowed.error();
    auto space = tx.spaces().find(old.value().original.spaceId);
    if (!space) return space.error();
    if (!space.value()) return ErrorCode::NotFound;
    auto valid = requireCreatePermission(actor.value(), *space.value());
    if (!valid) return valid.error();
    if (patch.end.value() <= old.value().durableOffset.value() ||
        patch.end.value() > old.value().original.length.value())
        return ErrorCode::InvalidArgument;
    {
        auto* repo = dynamic_cast<ContentRepository*>(&tx);
        if (!repo || !patch.synced || patch.synced->end != patch.end ||
            patch.synced->expected != patch.upload.generation || patch.synced->start != patch.upload.durableOffset)
            return ErrorCode::IntegrityError;
        auto before = repo->checkpoint(patch.upload.id);
        if (!before) return before.error();
        // 先由事务内的检查点推导新状态。磁盘线程只知道候选数据已经同步，不能决定哪个尾槽有效。
        auto point = confirmContentPatch(before.value(), old.value().generation, *patch.synced);
        if (!point) return point.error();
        pending.emplace(CommittedContentPatch{ old.value().id, old.value().generation, point.value(), patch.synced->changed });
        auto confirmed = repo->confirmPatch(patch.upload.id, *patch.synced);
        if (!confirmed) return confirmed.error();
    }
    auto next = old.value();
    next.durableOffset = patch.end;
    auto moved = progress(next, clock_.now());
    if (!moved) return moved.error();
    auto saved = save(tx, old.value(), next, &ctx, &clock_);
    // 回执必须携带条件更新后的代次。即便已写入索引，提交结果未知时也不能授权删旧槽。
    if (saved && pending) {
        pending->generation = saved.value().generation;
        receipt = std::move(pending);
    }
    return saved;
}
Result<Upload> UploadService::acceptComplete(const RequestContext& ctx, const CompleteUploadCommand& command) {
    auto refreshed = refresh(ctx, command.id);
    if (!refreshed) return refreshed.error();
    auto begun = store_.beginTransferWrite();
    if (!begun) return begun.error();
    auto& tx = *begun.value();
    auto actor = authenticate(tx.authorization(), ctx, clock_);
    if (!actor) return actor.error();
    auto old = require(tx.uploads(), command.id, actor.value().userId);
    if (!old) return old.error();
    auto u = old.value();
    if (u.state == UploadState::Completed || u.state == UploadState::Verifying || u.state == UploadState::Committing) {
        if (command.target && !(*command.target == u.target)) return ErrorCode::UploadStateConflict;
        if (u.state != UploadState::Completed) {
            auto allowed = active(u, clock_.now());
            if (!allowed) return allowed.error();
        }
        return u;
    }
    auto allowed = active(u, clock_.now());
    if (!allowed) return allowed.error();
    if (u.state != UploadState::Open && u.state != UploadState::Ready) return ErrorCode::UploadStateConflict;
    if (u.durableOffset.value() != u.original.length.value()) return ErrorCode::UploadIncomplete;
    if (command.target) u.target = *command.target;
    auto valid = target(tx, actor.value(), u.original.spaceId, u.target);
    if (!valid) return valid.error();
    if (u.state == UploadState::Ready) {
        auto name = availableName(tx.nodes(), u.original.spaceId, u.target);
        if (!name) return name.error();
    }
    if (u.state == UploadState::Open || !(u.target == old.value().target)) {
        auto moved = progress(u, clock_.now());
        if (!moved) return moved.error();
    }
    if (u.state == UploadState::Open) u.state = UploadState::Verifying;
    u.lastError.reset();
    auto event = audit(tx, u, TransferEventKind::AcceptComplete, ctx.requestId, clock_.now());
    if (!event) return event.error();
    return save(tx, old.value(), u, &ctx, &clock_);
}
Result<Upload> UploadService::recordVerification(UploadId id, UploadGeneration generation, Sha256 digest,
                                                 RequestId request) {
    auto begun = store_.beginTransferWrite();
    if (!begun) return begun.error();
    auto& tx = *begun.value();
    auto old = require(tx.uploads(), id);
    if (!old) return old.error();
    if (old.value().generation != generation || old.value().state != UploadState::Verifying) return ErrorCode::Conflict;
    auto enabled = background(tx.users(), old.value());
    if (!enabled) return enabled.error();
    auto allowed = active(old.value(), clock_.now());
    if (!allowed) return allowed.error();
    auto u = old.value();
    u.actualSha256 = digest;
    if (u.original.expectedSha256 && *u.original.expectedSha256 != digest) {
        u.state = UploadState::Failed;
        u.lastError = TransferFailure::ChecksumMismatch;
        if (auto ended = finishAt(u, nondecreasingEventTime(clock_.now(), u.createdAt, u.lastProgressAt), uploads_.time.retention); !ended)
            return ended.error();
        u.cleanupPending = true;
        if (auto released = releaseLogicalReservation(tx, u); !released) return released.error();
        auto event = audit(tx, u, TransferEventKind::Fail, request, clock_.now());
        if (!event) return event.error();
    } else {
        {
            auto* repo = dynamic_cast<ContentRepository*>(&tx);
            if (!repo) return ErrorCode::InternalError;
            auto sealed = repo->confirmSeal(id, generation, digest);
            if (!sealed) return sealed.error();
        }
        u.state = UploadState::Ready;
    }
    return save(tx, old.value(), u);
}
Result<Upload> UploadService::preparePublish(UploadId id, UploadGeneration generation) {
    auto candidate = ids_.blobId();
    if (!candidate) return candidate.error();
    auto begun = store_.beginTransferWrite();
    if (!begun) return begun.error();
    auto& tx = *begun.value();
    auto old = require(tx.uploads(), id);
    if (!old) return old.error();
    if (old.value().generation != generation || old.value().state != UploadState::Ready) return ErrorCode::Conflict;
    auto actor = background(tx.users(), old.value());
    if (!actor) return actor.error();
    auto allowed = active(old.value(), clock_.now());
    if (!allowed) return allowed.error();
    auto valid = target(tx, actor.value(), old.value().original.spaceId, old.value().target);
    if (valid) valid = availableName(tx.nodes(), old.value().original.spaceId, old.value().target);
    if (!valid) {
        const auto code = valid.error().code;
        if (code == ErrorCode::NameConflict || code == ErrorCode::NotFound || code == ErrorCode::ParentNotDirectory ||
            code == ErrorCode::DepthLimitExceeded) {
            auto u = old.value();
            u.lastError = code == ErrorCode::NameConflict         ? TransferFailure::NameConflict
                          : code == ErrorCode::ParentNotDirectory ? TransferFailure::ParentNotDirectory
                          : code == ErrorCode::DepthLimitExceeded ? TransferFailure::DepthLimitExceeded
                                                                  : TransferFailure::NotFound;
            auto saved = save(tx, old.value(), u);
            if (!saved) return saved.error();
        }
        return valid.error();
    }
    auto u = old.value();
    u.state = UploadState::Committing;
    if (!u.pendingBlobId) u.pendingBlobId = candidate.value();
    return save(tx, old.value(), u);
}
Result<Upload> UploadService::commitPublish(UploadId id, UploadGeneration generation, RequestId request) {
    auto node = nodes_.next();
    if (!node) return node.error();
    auto begun = store_.beginTransferWrite();
    if (!begun) return begun.error();
    auto& tx = *begun.value();
    auto old = require(tx.uploads(), id);
    if (!old) return old.error();
    if (old.value().state == UploadState::Completed) return old.value();
    if (old.value().generation != generation || old.value().state != UploadState::Committing ||
        !old.value().pendingBlobId || !old.value().actualSha256)
        return ErrorCode::Conflict;
    auto actor = background(tx.users(), old.value());
    if (!actor) return actor.error();
    auto u = old.value();
    auto valid = target(tx, actor.value(), u.original.spaceId, u.target);
    if (!valid) return valid.error();
    const auto publishedAt = nondecreasingEventTime(clock_.now(), u.createdAt, u.lastProgressAt);
    Blob blob{ *u.pendingBlobId, u.original.length, *u.actualSha256 };
    // 发布后不再需要备用尾槽，保留量可能小于登记时的预留量。
    ByteCount retained;
    auto* repo = dynamic_cast<ContentRepository*>(&tx);
    if (!repo) return ErrorCode::InternalError;
    {
        auto point = repo->checkpoint(id);
        if (!point) return point.error();
        const auto& c = point.value().content;
        if (c.length != blob.size || point.value().seal != u.actualSha256) return ErrorCode::IntegrityError;
        blob.format = c.format;
        blob.contentId = c.id;
        auto cost = contentCharge(c.format, c.length);
        if (!cost) return cost.error();
        retained = cost.value().retained;
    }
    auto inserted = tx.blobs().insert({ blob,
                                        BlobState::Available,
                                        publishedAt,
                                        publishedAt,
                                        Revision{},
                                        {},
                                        {},
                                        retained,
                                        {} });
    if (!inserted) return inserted.error();
    {
        // 先建立对象再移交内容索引。任一步出错都必须连同下面的节点与账目一起回滚，
        // 否则恢复时可能既找不到上传的检查点，也找不到能访问该内容的节点。
        auto published = repo->publishContent(id, generation, blob.id);
        if (!published) return published.error();
    }
    auto file = tx.nodes().insertFile(
        { { node.value(), u.original.spaceId, u.target.parentId, u.target.name, u.userId, publishedAt },
          *u.pendingBlobId });
    if (!file) return file.error();
    auto parent = tx.nodes().find(u.target.parentId);
    if (!parent) return parent.error();
    if (!parent.value()) return ErrorCode::IntegrityError;
    auto rev = tx.nodes().advanceRevision(u.target.parentId, parent.value()->metadata.revision, clock_.now());
    if (!rev) return rev.error();
    auto charge = scopes(tx.spaces(), u);
    if (!charge) return charge.error();
    for (const auto& scope : charge.value()) {
        auto r = tx.quotas().commitReservation(scope, reservation(u));
        if (!r) return r.error();
    }
    auto counted = tx.nodeAccounting().commitReservation(reservation(u).nodes);
    if (!counted) return counted.error();
    auto accounting = publishContentReservation(tx.storage(), { *blob.contentId, blob.format, blob.size });
    if (!accounting) return accounting.error();
    u.state = UploadState::Completed;
    u.location = StagingLocation::Object;
    u.resultNodeId = node.value();
    if (auto ended = finishAt(u, publishedAt, uploads_.time.retention); !ended)
        return ended.error();
    u.lastError.reset();
    auto event = audit(tx, u, TransferEventKind::Publish, request, clock_.now());
    if (!event) return event.error();
    return save(tx, old.value(), u);
}
Result<Upload> UploadService::markObject(UploadId id, UploadGeneration generation) {
    auto begun = store_.beginTransferWrite();
    if (!begun) return begun.error();
    auto& tx = *begun.value();
    auto old = require(tx.uploads(), id);
    if (!old) return old.error();
    if (old.value().generation != generation || old.value().state != UploadState::Committing)
        return ErrorCode::Conflict;
    if (old.value().location == StagingLocation::Object) return old.value();
    auto u = old.value();
    u.location = StagingLocation::Object;
    return save(tx, old.value(), u);
}
Result<Upload> UploadService::publicationConflict(UploadId id, UploadGeneration generation, TransferFailure failure) {
    auto begun = store_.beginTransferWrite();
    if (!begun) return begun.error();
    auto& tx = *begun.value();
    auto old = require(tx.uploads(), id);
    if (!old) return old.error();
    if (old.value().generation != generation || old.value().state != UploadState::Committing)
        return ErrorCode::Conflict;
    auto u = old.value();
    u.state = UploadState::Ready;
    u.location = StagingLocation::Object;
    u.lastError = failure;
    return save(tx, old.value(), u);
}
Result<Upload> UploadService::cancel(const RequestContext& ctx, UploadId id) {
    auto begun = store_.beginTransferWrite();
    if (!begun) return begun.error();
    auto& tx = *begun.value();
    auto actor = authenticate(tx.authorization(), ctx, clock_);
    if (!actor) return actor.error();
    auto old = require(tx.uploads(), id, actor.value().userId);
    if (!old) return old.error();
    if (old.value().state == UploadState::Committing) return ErrorCode::UploadCommitInProgress;
    if (old.value().state == UploadState::Completed) return ErrorCode::UploadStateConflict;
    if (isTerminal(old.value().state)) return old.value();
    auto u = old.value();
    u.state = UploadState::Cancelled;
    u.cleanupPending = true;
    if (auto ended = finishAt(u, nondecreasingEventTime(clock_.now(), u.createdAt, u.lastProgressAt), uploads_.time.retention); !ended)
        return ended.error();
    u.lastError = TransferFailure::UploadCancelled;
    if (auto released = releaseLogicalReservation(tx, u); !released) return released.error();
    auto event = audit(tx, u, TransferEventKind::Cancel, ctx.requestId, clock_.now());
    if (!event) return event.error();
    return save(tx, old.value(), u, &ctx, &clock_);
}
Result<Upload> UploadService::terminate(UploadId id, UploadGeneration generation, UploadState state,
                                        TransferFailure failure, RequestId request) {
    if (state != UploadState::Cancelled && state != UploadState::Expired && state != UploadState::Failed)
        return ErrorCode::InvalidArgument;
    auto begun = store_.beginTransferWrite();
    if (!begun) return begun.error();
    auto& tx = *begun.value();
    auto old = require(tx.uploads(), id);
    if (!old) return old.error();
    if (old.value().generation != generation) return ErrorCode::Conflict;
    if (isTerminal(old.value().state)) return old.value();
    auto u = old.value();
    u.state = state;
    u.cleanupPending = true;
    if (auto ended = finishAt(u, nondecreasingEventTime(clock_.now(), u.createdAt, u.lastProgressAt), uploads_.time.retention); !ended)
        return ended.error();
    u.lastError = failure;
    if (auto released = releaseLogicalReservation(tx, u); !released) return released.error();
    auto event = audit(tx, u,
                       state == UploadState::Expired     ? TransferEventKind::Expire
                       : state == UploadState::Cancelled ? TransferEventKind::Cancel
                                                         : TransferEventKind::Fail,
                       request, clock_.now());
    if (!event) return event.error();
    return save(tx, old.value(), u);
}
Result<Upload> UploadService::confirmCleanup(UploadId id, UploadGeneration generation) {
    auto begun = store_.beginTransferWrite();
    if (!begun) return begun.error();
    auto& tx = *begun.value();
    auto old = require(tx.uploads(), id);
    if (!old) return old.error();
    if (old.value().generation != generation || !isTerminal(old.value().state)) return ErrorCode::Conflict;
    if (!old.value().cleanupPending) return old.value();
    ByteCount physical;
    // 释放索引前先取得原格式的预留量，不能把逻辑文件长度当作加密内容的占用。
    {
        auto* repo = dynamic_cast<ContentRepository*>(&tx);
        if (!repo) return ErrorCode::InternalError;
        auto point = repo->checkpoint(id);
        if (!point) return point.error();
        const auto& c = point.value().content;
        auto cost = contentCharge(c.format, c.length);
        if (!cost) return cost.error();
        physical = cost.value().reservation;
        auto cleared = repo->releaseContent(id, generation);
        if (!cleared) return cleared.error();
    }
    auto released = tx.storage().releaseReservation(physical);
    if (!released) return released.error();
    auto u = old.value();
    u.cleanupPending = false;
    return save(tx, old.value(), u);
}
Result<StorageView> UploadService::storage(const RequestContext& ctx) {
    auto read = store_.beginTransferRead();
    if (!read) return read.error();
    auto actor = authenticate(read.value()->authorization(), ctx, clock_);
    if (!actor) return actor.error();
    if (actor.value().role != UserRole::Administrator) return ErrorCode::Forbidden;
    auto id = instance(read.value()->settings());
    if (!id) return id.error();
    return readStorage(*read.value(), id.value());
}
Result<StorageView> readStorage(TransferReadSnapshot& read, InstanceId id) {
    auto accounting = read.storage().get();
    if (!accounting) return accounting.error();
    auto* drive = dynamic_cast<DriveReadSnapshot*>(&read);
    if (!drive) return ErrorCode::InternalError;
    auto gc = drive->blobLifecycle().gcStatistics();
    if (!gc) return gc.error();
    auto nodes = drive->nodeAccounting().get();
    if (!nodes) return nodes.error();
    if (!validateStorageStatistics(gc.value(), accounting.value().retained) || !validateNodeAccounting(nodes.value()))
        return ErrorCode::IntegrityError;
    return StorageView{ id, accounting.value(), {}, gc.value(), nodes.value() };
}
Result<StorageView> UploadService::setBudget(const RequestContext& ctx, const SetStorageBudgetCommand& command) {
    auto begun = store_.beginTransferWrite();
    if (!begun) return begun.error();
    auto& tx = *begun.value();
    auto actor = authenticate(tx.authorization(), ctx, clock_);
    if (!actor) return actor.error();
    if (actor.value().role != UserRole::Administrator) return ErrorCode::Forbidden;
    auto id = instance(tx.settings());
    if (!id) return id.error();
    if (command.condition.instance != id.value()) return ErrorCode::PreconditionFailed;
    auto before = tx.storage().get();
    if (!before) return before.error();
    auto changed = tx.storage().setBudget(command.condition.revision, command.budget);
    if (!changed) return changed.error();
    if (changed.value().revision != before.value().revision) {
        auto event = tx.transferAudit().append(
            { TransferEventKind::StorageLimit, ctx.requestId, actor.value().userId, {}, clock_.now(), {}, SettingChange<ByteCount>{ before.value().budget, changed.value().budget } });
        if (!event) return event.error();
    }
    auto final = authenticate(tx.authorization(), ctx, clock_);
    if (!final) return final.error();
    auto* drive = dynamic_cast<DriveTransaction*>(&tx);
    if (!drive) return ErrorCode::InternalError;
    auto gc = drive->blobs().gcStatistics();
    if (!gc) return gc.error();
    auto nodes = drive->nodeAccounting().get();
    if (!nodes) return nodes.error();
    if (!validateStorageStatistics(gc.value(), changed.value().retained) || !validateNodeAccounting(nodes.value()))
        return ErrorCode::IntegrityError;
    auto committed = tx.commit();
    if (!committed) return committed.error();
    return StorageView{ id.value(), changed.value(), {}, gc.value(), nodes.value() };
}
}  // namespace anof
