#include <anof/application/ports/AccountDeletionStore.h>
#include <anof/application/ports/ContentStore.h>
#include <anof/application/ports/HistoryDeletion.h>
#include <anof/application/ports/UploadCapacityRepository.h>
#include <anof/application/transfer/RecycledIndex.h>
#include <anof/application/transfer/TransferRecovery.h>
#include <anof/domain/drive/DirectoryPolicy.h>

#include <functional>
#include <map>

namespace anof {
namespace {
// 仅供持锁启动校验：用完整时间域枚举所有条目，不执行到期清理，也不伪造用户Session。
// 每页16项、每棵树最多1000成员，不把全实例节点载入内存。
Result<void> visitTrash(DriveReadSnapshot& r, const std::function<Result<void>(const TrashEntry&, const TreeSnapshot&)>& visit) {
    std::optional<TrashExpiryPosition> after;
    do {
        auto page = r.trash().expired(UtcTime::max(), PageSize::from(16).value(), after);
        if (!page) return page.error();
        for (const auto& entry : page.value().items) {
            auto tree = r.tree().trashSubtree(entry.id, {});
            if (!tree) return tree.error();
            if (tree.value().root != entry.rootNodeId) return ErrorCode::IntegrityError;
            auto summary = summarizeTree(tree.value());
            if (!summary) return summary.error();
            if (summary.value().total.nodes != entry.nodeCount || summary.value().total.bytes != entry.logicalBytes ||
                summary.value().soleCreator != entry.soleCreatorId) return ErrorCode::IntegrityError;
            for (const auto& m : tree.value().members) {
                if (m.node.metadata.spaceId != entry.spaceId || m.node.metadata.updatedAt < entry.deletedAt) return ErrorCode::IntegrityError;
                if (auto* file = std::get_if<FileContentMetadata>(&m.node.content)) {
                    if (!m.blobId) return ErrorCode::IntegrityError;
                    auto blob = r.blobLifecycle().record(*m.blobId);
                    if (!blob) return blob.error();
                    if (!blob.value() || blob.value()->state == BlobState::Deleting ||
                        blob.value()->content.size.value() != file->size.value() || blob.value()->content.sha256.bytes() != file->sha256)
                        return ErrorCode::IntegrityError;
                }
            }
            auto checked = visit(entry, tree.value());
            if (!checked) return checked;
        }
        after = page.value().next;
    } while (after);
    return {};
}

/// 在遍历期间分别累计逻辑字节和节点数量，避免把物理保留量混入用户额度。
struct Totals {
    ByteCount bytes;
    NodeCount nodes;
};

/// 两项加法均成功后才更新汇总，避免计数溢出留下半份结果。
Result<void> add(Totals& value, std::int64_t bytes, std::int64_t nodes) {
    auto b = value.bytes.add(bytes);
    auto n = value.nodes.add(nodes);
    if (!b || !n) return ErrorCode::IntegrityError;
    value = { b.value(), n.value() };
    return {};
}

/// 从指定目录递归核对活动节点，按贡献者过滤时仍须遍历其他人创建的目录。
Result<void> countTree(TransferReadSnapshot& r, const Space& space, NodeId parent, std::optional<UserId> contributor,
                       Totals& total, unsigned depth = 0) {
    if (depth > 128) return ErrorCode::IntegrityError;
    auto node = r.nodes().find(parent);
    if (!node) return node.error();
    if (!node.value()) return ErrorCode::IntegrityError;
    if (node.value()->metadata.spaceId != space.id || (space.ownerId && node.value()->metadata.createdBy != *space.ownerId)) return ErrorCode::IntegrityError;
    if (!contributor || node.value()->metadata.createdBy == *contributor) {
        auto a = add(total, 0, 1);
        if (!a) return a;
    }
    std::optional<ChildPosition> after;
    do {
        auto page = r.nodes().listChildren(space.id, parent, PageSize::from(64).value(), after);
        if (!page) return page.error();
        for (const auto& child : page.value().items) {
            if (child.metadata.spaceId != space.id || child.metadata.parentId != parent || (space.ownerId && child.metadata.createdBy != *space.ownerId)) return ErrorCode::IntegrityError;
            if (auto* file = std::get_if<FileContentMetadata>(&child.content)) {
                auto blob = r.blobs().findByNode(child.metadata.id);
                if (!blob) return blob.error();
                if (!blob.value() || blob.value()->size.value() != file->size.value() ||
                    blob.value()->sha256.bytes() != file->sha256)
                    return ErrorCode::IntegrityError;
                if (!contributor || child.metadata.createdBy == *contributor) {
                    auto a = add(total, file->size.value(), 1);
                    if (!a) return a;
                }
            } else {
                auto a = countTree(r, space, child.metadata.id, contributor, total, depth + 1);
                if (!a) return a;
            }
        }
        after = page.value().next;
    } while (after);
    return {};
}

/// 账本的逻辑预留与回收占用，按权限域独立累计。
struct Charges {
    Totals reserved, trash;
};
/// 先按在册及注销中账户确定合法键，上传与回收成员不能自行扩张账本集合。
struct StartupIndex {
    std::map<SpaceId, Space> spaces;
    std::optional<SpaceId> shared;
    std::map<SpaceId, Charges> bySpace;
    std::map<UserId, Charges> contributions;
    recovery::RecycledIndex recycled;

    Result<void> charge(SpaceId id, UserId user, std::int64_t bytes, bool active) {
        auto it = spaces.find(id);
        if (it == spaces.end()) return ErrorCode::IntegrityError;
        const auto& space = it->second;
        if (space.kind == SpaceKind::Private && space.ownerId != user) return ErrorCode::IntegrityError;
        auto& both = bySpace[id];
        auto total = add(active ? both.reserved : both.trash, bytes, 1);
        if (!total || space.kind == SpaceKind::Private) return total;
        auto found = contributions.find(user);
        // 已注销者仍可拥有公共回收成员，但不会再有活动上传。
        if (found == contributions.end()) {
            if (active) return ErrorCode::IntegrityError;
            return {};
        }
        return add(active ? found->second.reserved : found->second.trash, bytes, 1);
    }
};

/// 将活动树和一次遍历得到的预留、回收汇总与同一快照的持久账目核对。
Result<void> checkQuota(DriveReadSnapshot& r, const Space& space, std::optional<UserId> user, const Charges& charges) {
    Totals used = charges.trash;
    auto counted = countTree(r, space, space.rootNodeId, user, used);
    if (!counted) return counted;
    auto quota = r.quotas().get(user ? QuotaScope{ PublicContributionQuota{ space.id, *user } }
                                     : QuotaScope{ SpaceQuota{ space.id } });
    if (!quota) return quota.error();
    const auto& q = quota.value().state;
    if (q.reserved.bytes != charges.reserved.bytes || q.reserved.nodes != charges.reserved.nodes || q.used.bytes != used.bytes ||
        q.used.nodes != used.nodes)
        return ErrorCode::IntegrityError;
    return {};
}
}  // namespace
Result<void> auditTransferMetadata(TransferMetadataStore& store, UtcTime now) {
    auto* drive = dynamic_cast<DriveMetadataStore*>(&store);
    if (!drive) return ErrorCode::InternalError;
    auto opened = drive->beginDriveRead();
    if (!opened) return opened.error();
    auto& r = *opened.value();
    auto pending = r.maintenanceState().hasPendingRuns();
    if (!pending) return pending.error();
    if (pending.value()) return ErrorCode::IntegrityError;
    auto storage = r.storage().get();
    if (!storage) return storage.error();
    StartupIndex index;
    std::optional<UserListPosition> userAfter;
    auto auditUser = [&](UserId user) -> Result<void> {
        if (index.contributions.size() >= kInstanceNodeLimit - 1 || !index.contributions.emplace(user, Charges{}).second)
            return ErrorCode::IntegrityError;
        auto accessible = r.spaces().listAccessible(user);
        if (!accessible) return accessible.error();
        bool personal = false, common = false;
        for (const auto& space : accessible.value()) {
            if (space.kind == SpaceKind::Private) {
                if (personal || space.ownerId != user || !index.spaces.emplace(space.id, space).second) return ErrorCode::IntegrityError;
                personal = true;
            } else {
                if (common || space.ownerId || (index.shared && *index.shared != space.id)) return ErrorCode::IntegrityError;
                common = true;
                index.shared = space.id;
                const auto& stored = index.spaces.emplace(space.id, space).first->second;
                if (stored.kind != SpaceKind::Public || stored.rootNodeId != space.rootNodeId) return ErrorCode::IntegrityError;
            }
        }
        if (!common || !personal) return ErrorCode::IntegrityError;
        return {};
    };
    do {
        auto users = r.users().list(PageSize::from(64).value(), userAfter);
        if (!users) return users.error();
        for (const auto& user : users.value().items) {
            auto checked = auditUser(user.id);
            if (!checked) return checked;
        }
        userAfter = users.value().next;
    } while (userAfter);
    // 在注销完成前，私有根与剩余节点仍占用全局账本。普通成员列表已不再包含这些身份。
    if (auto* view = dynamic_cast<AccountDeletionReadSnapshot*>(&r)) {
        std::optional<UserId> after;
        do {
            auto page = view->deletions().unfinished(PageSize::from(64).value(), after);
            if (!page) return page.error();
            for (const auto& task : page.value().items) {
                auto checked = auditUser(task.status.userId);
                if (!checked) return checked;
            }
            after = page.value().next;
        } while (after);
    }
    if (!index.shared) return ErrorCode::IntegrityError;
    auto checkedTrash = visitTrash(r, [&](const auto& entry, const auto& tree) -> Result<void> {
        for (const auto& member : tree.members) {
            const auto& meta = member.node.metadata;
            if (!index.recycled.insert(meta.id, { entry.spaceId, meta.createdBy, member.blobId })) return ErrorCode::IntegrityError;
            if (entry.spaceId == *index.shared && !index.contributions.count(meta.createdBy)) {
                auto* view = dynamic_cast<AccountDeletionReadSnapshot*>(&r);
                if (!view) return ErrorCode::IntegrityError;
                auto lifecycle = view->deletions().lifecycle(meta.createdBy);
                if (!lifecycle) return lifecycle.error();
                if (lifecycle.value() != AccountLifecycle::Deleted) return ErrorCode::IntegrityError;
            }
            auto file = std::get_if<FileContentMetadata>(&member.node.content);
            if (bool(file) != member.blobId.has_value()) return ErrorCode::IntegrityError;
            auto charged = index.charge(entry.spaceId, meta.createdBy, file ? file->size.value() : 0, false);
            if (!charged) return charged;
        }
        return {};
    });
    if (!checkedTrash) return checkedTrash;
    ByteCount retained, reservedBytes;
    std::optional<BlobId> blobAfter;
    do {
        auto page = r.blobs().list(PageSize::from(64).value(), blobAfter);
        if (!page) return page.error();
        for (const auto& b : page.value().items) {
            auto ref = r.blobs().hasNodeReference(b.id);
            if (!ref) return ref.error();
            auto record = r.blobLifecycle().record(b.id);
            if (!record) return record.error();
            if (!record.value()) return ErrorCode::IntegrityError;
            const auto& row = *record.value();
            auto upload = r.blobs().hasUploadReference(b.id);
            if (!upload) return upload.error();
            // 发布持有不应与已提交Blob双重占用同一个对象key。
            if (upload.value() || (ref.value() && (row.state == BlobState::Deleting || row.unreferencedAt)) ||
                (!ref.value() && !row.unreferencedAt)) return ErrorCode::IntegrityError;
            if (!validateBlobRecord(row)) return ErrorCode::IntegrityError;
            auto n = retained.add(row.chargedBytes.value());
            if (!n) return ErrorCode::IntegrityError;
            retained = n.value();
        }
        blobAfter = page.value().next;
    } while (blobAfter);
    auto* reader = dynamic_cast<ContentReader*>(&r);
    if (!reader) return ErrorCode::InternalError;
    // 逻辑取消会立即释放成员额度，物理预留却要保留到删文件并确认清理之后。两组都必须计入。
    for (auto scan : { UploadScan::Active, UploadScan::CleanupPending }) {
        std::optional<UploadPosition> after;
        do {
            auto page = r.uploads().scan(scan, now, PageSize::from(64).value(), after);
            if (!page) return page.error();
            for (const auto& u : page.value().items) {
                if (scan == UploadScan::Active) {
                    auto charged = index.charge(u.original.spaceId, u.userId, u.original.length.value(), true);
                    if (!charged) return charged;
                }
                auto point = reader->checkpoint(u.id);
                if (!point) return point.error();
                const auto& c = point.value().content;
                if (c.length != u.original.length || point.value().confirmed != u.durableOffset)
                    return ErrorCode::IntegrityError;
                auto cost = contentCharge(c.format, c.length);
                if (!cost) return cost.error();
                auto n = reservedBytes.add(cost.value().reservation.value());
                if (!n) return ErrorCode::IntegrityError;
                reservedBytes = n.value();
            }
            after = page.value().next;
        } while (after);
    }
    auto statistics = r.blobLifecycle().gcStatistics();
    if (!statistics) return statistics.error();
    if (!validateStorageStatistics(statistics.value(), storage.value().retained)) return ErrorCode::IntegrityError;
    // 隔离文件独立于对象账本。不可用和待删除对象已计入 retained，不能再加一次。
    auto physical = retained.add(statistics.value().quarantinedBytes.value());
    if (!physical) return ErrorCode::IntegrityError;
    if (physical.value() != storage.value().retained || reservedBytes != storage.value().reserved)
        return ErrorCode::IntegrityError;
    // 公共贡献重复计入空间账本，只累加空间级节点数。
    NodeCount usedNodes, reservedNodes;
    for (const auto& [id, space] : index.spaces) {
        auto checked = checkQuota(r, space, {}, index.bySpace[id]);
        if (!checked) return checked;
        auto quota = r.quotas().get(SpaceQuota{ id });
        if (!quota) return quota.error();
        auto used = usedNodes.add(quota.value().state.used.nodes.value());
        auto reserved = reservedNodes.add(quota.value().state.reserved.nodes.value());
        if (!used || !reserved || used.value().value() > kInstanceNodeLimit - reserved.value().value()) return ErrorCode::IntegrityError;
        usedNodes = used.value();
        reservedNodes = reserved.value();
    }
    for (const auto& [user, charges] : index.contributions) {
        auto checked = checkQuota(r, index.spaces.at(*index.shared), user, charges);
        if (!checked) return checked;
        std::optional<UploadPosition> after;
        do {
            auto page = r.uploads().list(user, PageSize::from(64).value(), after);
            if (!page) return page.error();
            for (const auto& u : page.value().items)
                if (u.state == UploadState::Completed) {
                    if (!u.resultNodeId || !u.pendingBlobId || !u.actualSha256) return ErrorCode::IntegrityError;
                    auto node = r.nodes().find(*u.resultNodeId);
                    if (!node) return node.error();
                    auto blob = r.blobs().findByNode(*u.resultNodeId);
                    if (!blob) return blob.error();
                    auto hidden = index.recycled.find(*u.resultNodeId);
                    if (u.resultDeletedAt) {
                        if (node.value() || hidden) return ErrorCode::IntegrityError;
                        continue;
                    }
                    if (hidden) {
                        const auto& member = *hidden;
                        if (node.value() || !member.blob || member.space != u.original.spaceId || member.creator != u.userId) return ErrorCode::IntegrityError;
                        blob = r.blobs().find(*member.blob);
                        if (!blob) return blob.error();
                    } else if (!node.value() || node.value()->metadata.spaceId != u.original.spaceId || node.value()->metadata.createdBy != u.userId)
                        return ErrorCode::IntegrityError;
                    if (!blob.value() || blob.value()->id != *u.pendingBlobId || blob.value()->size != u.original.length || blob.value()->sha256 != *u.actualSha256)
                        return ErrorCode::IntegrityError;
                }
            after = page.value().next;
        } while (after);
    }
    auto ledger = r.nodeAccounting().get();
    if (!ledger) return ledger.error();
    if (ledger.value().used != usedNodes || ledger.value().reserved != reservedNodes) return ErrorCode::IntegrityError;
    return {};
}
Result<void> forgetTerminalUploads(TransferMetadataStore& store, UtcTime now, PageSize limit, std::optional<UserId> user,
                                   PruneOrder order) {
    auto opened = store.beginTransferWrite();
    if (!opened) return opened.error();
    auto& tx = *opened.value();
    auto* rows = dynamic_cast<UploadCapacityRepository*>(&tx.uploads());
    if (!rows) return ErrorCode::InternalError;
    auto* history = dynamic_cast<UploadDeletionRepository*>(&tx.uploads());
    if (!history) return ErrorCode::InternalError;

    // 清理共用一个批次。遇限时优先腾出业务名额，在线巡检每轮交换顺序，批量为 1 也能推进。
    const bool evidenceFirst = order == PruneOrder::EvidenceFirst;
    auto remaining = limit.value();
    for (bool evidence : { evidenceFirst, !evidenceFirst }) {
        auto budget = PageSize::from(remaining).value();
        auto removed = evidence ? history->pruneDeleted(now, budget) : rows->pruneExpiredHistory(now, budget, user);
        if (!removed) return removed.error();
        if (removed.value() > static_cast<std::size_t>(remaining)) return ErrorCode::IntegrityError;
        remaining -= static_cast<std::int64_t>(removed.value());
        if (!remaining) break;
    }
    return tx.commit();
}
}  // namespace anof
