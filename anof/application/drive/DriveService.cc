#include <anof/application/batch/BatchSession.h>
#include <anof/application/drive/CopyNode.h>
#include <anof/application/drive/DriveService.h>
#include <anof/application/drive/PurgeTree.h>
#include <anof/application/ports/BrowseMetadataStore.h>
#include <anof/application/ports/DirectoryCopyRepository.h>
#include <anof/domain/drive/DirectoryPolicy.h>

#include <algorithm>
#include <map>

namespace anof {
namespace {
/// 加载空间并检查当前操作者能否在其中进行节点操作。
Result<Space> accessible(SpaceReader& spaces, const Principal& actor, SpaceId id) {
    auto space = spaces.find(id);
    if (!space) return space.error();
    if (!space.value()) return ErrorCode::NotFound;
    auto allowed = requireCreatePermission(actor, *space.value());
    if (!allowed) return allowed.error();
    return *space.value();
}

/// 先按节点定位空间，再核对其访问权限，不能只检查目标父目录。
Result<NodeDetails> visible(NodeReader& nodes, SpaceReader& spaces, const Principal& actor, NodeId id) {
    auto node = nodes.find(id);
    if (!node) return node.error();
    if (!node.value()) return ErrorCode::NotFound;
    auto space = accessible(spaces, actor, node.value()->metadata.spaceId);
    if (!space) return space.error();
    return *node.value();
}

/// 公共空间的普通成员只可见整棵子树均归自己创建的回收项。
Result<TrashEntry> visible(TrashReader& trash, SpaceReader& spaces, const Principal& actor, TrashId id) {
    auto entry = trash.find(id);
    if (!entry) return entry.error();
    if (!entry.value()) return ErrorCode::NotFound;
    auto space = accessible(spaces, actor, entry.value()->spaceId);
    if (!space) return space.error();
    if (space.value().kind == SpaceKind::Public && actor.role != UserRole::Administrator &&
        entry.value()->soleCreatorId != actor.userId) return ErrorCode::NotFound;
    return *entry.value();
}
Result<InstanceId> instance(SettingsReader& settings) {
    auto value = settings.get();
    if (!value) return value.error();
    if (!value.value()) return ErrorCode::IntegrityError;
    return value.value()->instanceId;
}

/// 用提交时的时钟再检查会话，并确认执行期间操作者和权限未变化。
Result<void> finish(DriveTransaction& tx, const RequestContext& ctx, const Principal& actor, Clock& clock) {
    auto final = tx.authorization().requireActiveSession(ctx.credential, clock.now());
    if (!final) return final.error();
    if (final.value().userId != actor.userId || final.value().authEpoch != actor.authEpoch || final.value().role != actor.role)
        return ErrorCode::Unauthenticated;
    return tx.commit();
}

/// 核对节点标识和版本，不能用回收记录的版本代替。
Result<void> condition(const DriveCondition& value, const NodeDetails& n) {
    const auto* c = std::get_if<NodeCondition>(&value);
    if (!c || c->id != n.metadata.id || c->revision != n.metadata.revision) return ErrorCode::PreconditionFailed;
    return {};
}

/// 核对回收项本身的版本，原节点可能已经历多次删除与恢复。
Result<void> condition(const DriveCondition& value, const TrashEntry& t) {
    const auto* c = std::get_if<TrashCondition>(&value);
    if (!c || c->id != t.id || c->revision != t.revision) return ErrorCode::PreconditionFailed;
    return {};
}

/// 用当前请求和已验证的操作者记录文件变更，由调用方统一提交。
Result<void> event(DriveTransaction& tx, const RequestContext& ctx, const Principal& actor, Clock& clock, DriveAction action) {
    return tx.driveAudit().append({ ctx.requestId, clock.now(), actor.userId, std::move(action) });
}
}  // namespace
Result<NodeDetails> DriveService::execute(const RequestContext& ctx, const UpdateNodeCommand& c, const Principal* batchActor) {
    auto opened = store_.beginDriveWrite();
    if (!opened) return opened.error();
    auto& tx = *opened.value();
    auto actor = requireBatchSession(tx.authorization(), ctx.credential, clock_.now(), batchActor);
    if (!actor) return actor.error();
    auto node = visible(tx.nodes(), tx.spaces(), actor.value(), c.id);
    if (!node) return node.error();
    Result<void> valid;
    auto space = accessible(tx.spaces(), actor.value(), node.value().metadata.spaceId);
    if (!space) return space.error();
    auto tree = tx.tree().activeSubtree(c.id, {});
    if (!tree) return tree.error();
    valid = requireTreeMutation(actor.value(), space.value(), tree.value());
    if (!valid) return valid.error();
    valid = validateDriveCommand(c);
    if (!valid) return valid.error();
    valid = condition(c.condition, node.value());
    if (!valid) return valid.error();
    const auto before = node.value().metadata;
    if (!before.parentId) return ErrorCode::Forbidden;
    const auto parent = c.parent.value_or(*before.parentId);
    auto destination = visible(tx.nodes(), tx.spaces(), actor.value(), parent);
    if (!destination) return destination.error();
    auto moved = tx.tree().move({ tree.value(), std::get<NodeCondition>(c.condition), parent, c.name.value_or(before.name), clock_.now() });
    if (!moved) return moved.error();
    if (moved.value().metadata.revision != before.revision) {
        if (parent != *before.parentId)
            valid = event(tx, ctx, actor.value(), clock_, NodeMoved{ c.id, *before.parentId, parent });
        else
            valid = event(tx, ctx, actor.value(), clock_, NodeRenamed{ c.id });
        if (!valid) return valid.error();
    }
    valid = finish(tx, ctx, actor.value(), clock_);
    if (!valid) return valid.error();
    return std::move(moved).value();
}
Result<NodeDetails> DriveService::execute(const RequestContext& ctx, const CopyNodeCommand& c) {
    auto opened = store_.beginDriveWrite();
    if (!opened) return opened.error();
    auto& tx = *opened.value();
    auto actor = tx.authorization().requireActiveSession(ctx.credential, clock_.now());
    if (!actor) return actor.error();
    auto source = visible(tx.nodes(), tx.spaces(), actor.value(), c.id);
    if (!source) return source.error();
    auto valid = validateDriveCommand(c);
    if (!valid) return valid.error();
    auto space = accessible(tx.spaces(), actor.value(), c.space);
    if (!space) return space.error();
    auto path = tx.nodes().findActiveDirectoryPath(c.space, c.parent);
    if (!path) return path.error();
    valid = validateDirectoryParent(space.value(), c.parent, path.value());
    if (!valid) return valid.error();
    valid = condition(c.condition, source.value());
    if (!valid) return valid.error();
    std::optional<TreeSnapshot> tree;
    if (std::holds_alternative<DirectoryContent>(source.value().content)) {
        if (!source.value().metadata.parentId) return ErrorCode::Forbidden;
        auto read = tx.tree().activeSubtree(c.id, {});
        if (!read) return read.error();
        tree.emplace(std::move(read).value());
    }
    std::vector<NodeId> created;
    auto copied = copyAuthorizedNode(tx, ctx, actor.value(), c, space.value(), path.value(), std::move(tree), nodes_, clock_, created);
    if (!copied) return copied.error();
    valid = finish(tx, ctx, actor.value(), clock_);
    if (!valid) return valid.error();
    return copied;
}

Result<NodeDetails> copyAuthorizedNode(DriveTransaction& tx, const RequestContext& ctx, const Principal& actor,
                                       const CopyNodeCommand& c, const Space& space, const DirectoryPath& path,
                                       std::optional<TreeSnapshot> tree, NodeIdGenerator& nodes, Clock& clock,
                                       std::vector<NodeId>& created) {
    Result<void> valid;
    if (tree) {
        auto* copies = dynamic_cast<DirectoryCopyRepository*>(&tx);
        if (!copies) return ErrorCode::InternalError;
        auto summary = summarizeTree(*tree);
        if (!summary) return summary.error();
        for (const auto& ancestor : path)
            if (ancestor.id == c.id) return ErrorCode::DirectoryCycle;
        if (path.size() + summary.value().height > kMaxDirectoryDepth)
            return ErrorCode::DepthLimitExceeded;
        std::multimap<NodeId, NodeId> children;
        for (const auto& member : tree->members) {
            const auto& meta = member.node.metadata;
            if (meta.id != c.id) children.emplace(*meta.parentId, meta.id);
        }
        // 仓储返回的子树不保证父节点在前。按层分配新标识，使每个后代都能解析到已映射的父目录。
        std::vector<NodeId> order{ c.id };
        std::vector<CopyNodeMapping> mapping;
        for (std::size_t n = 0; n < order.size(); ++n) {
            const auto current = order[n];
            auto fresh = nodes.next();
            if (!fresh) return fresh.error();
            created.push_back(fresh.value());
            mapping.push_back({ current, fresh.value() });
            auto range = children.equal_range(current);
            for (auto it = range.first; it != range.second; ++it) order.push_back(it->second);
        }
        auto scopes = directoryQuotaScopes(actor, space);
        if (!scopes) return scopes.error();
        for (const auto& scope : scopes.value()) {
            valid = tx.quotas().chargeUsed(scope, summary.value().total);
            if (!valid) return valid.error();
        }
        valid = tx.nodeAccounting().chargeUsed(summary.value().total.nodes);
        if (!valid) return valid.error();
        DirectoryCopyPlan plan{ std::move(*tree), std::get<NodeCondition>(c.condition), c.space, { c.parent, path.back().revision }, c.name, actor.userId, clock.now(), std::move(mapping) };
        auto copied = copies->copyDirectory(plan, ctx.requestId);
        if (!copied) return copied.error();
        return copied;
    }
    auto content = tx.blobs().findByNode(c.id);
    if (!content) return content.error();
    if (!content.value()) return ErrorCode::IntegrityError;
    auto blob = tx.blobs().record(content.value()->id);
    if (!blob) return blob.error();
    if (!blob.value()) return ErrorCode::IntegrityError;
    if (blob.value()->state == BlobState::Unavailable) return ErrorCode::IntegrityError;
    if (blob.value()->state != BlobState::Available) return ErrorCode::Retryable;
    auto id = nodes.next();
    if (!id) return id.error();
    auto scopes = directoryQuotaScopes(actor, space);
    if (!scopes) return scopes.error();
    const QuotaDelta delta{ ByteCount::from(content.value()->size.value()).value(), NodeCount::from(1).value() };
    for (const auto& scope : scopes.value()) {
        valid = tx.quotas().chargeUsed(scope, delta);
        if (!valid) return valid.error();
    }
    valid = tx.nodeAccounting().chargeUsed(delta.nodes);
    if (!valid) return valid.error();
    const auto at = std::max(clock.now(), blob.value()->createdAt);
    auto result = tx.nodes().insertFile({ { id.value(), c.space, c.parent, c.name, actor.userId, at }, content.value()->id });
    if (!result) return result.error();
    auto rev = tx.nodes().advanceRevision(c.parent, path.back().revision, at);
    if (!rev) return rev.error();
    valid = event(tx, ctx, actor, clock, FileCopied{ c.id, id.value() });
    if (!valid) return valid.error();
    created.push_back(id.value());
    return std::move(result).value();
}
Result<TrashView> DriveService::execute(const RequestContext& ctx, const TrashNodeCommand& c, const Principal* batchActor) {
    auto* browse = dynamic_cast<BrowseMetadataStore*>(&store_);
    if (!browse) return ErrorCode::InternalError;
    auto opened = browse->beginBrowseWrite();
    if (!opened) return opened.error();
    auto& tx = *opened.value();
    auto actor = requireBatchSession(tx.authorization(), ctx.credential, clock_.now(), batchActor);
    if (!actor) return actor.error();
    auto node = visible(tx.nodes(), tx.spaces(), actor.value(), c.id);
    if (!node) return node.error();
    Result<void> valid;
    auto space = accessible(tx.spaces(), actor.value(), node.value().metadata.spaceId);
    if (!space) return space.error();
    auto tree = tx.tree().activeSubtree(c.id, {});
    if (!tree) return tree.error();
    valid = requireTreeMutation(actor.value(), space.value(), tree.value());
    if (!valid) return valid.error();
    valid = condition(c.condition, node.value());
    if (!valid) return valid.error();
    auto summary = summarizeTree(tree.value());
    if (!summary) return summary.error();
    const auto at = std::max(clock_.now(), summary.value().latestEvent);
    auto expiry = trashExpiry(at);
    if (!expiry) return expiry.error();
    auto id = ids_.trashId();
    if (!id) return id.error();
    auto identity = instance(tx.settings());
    if (!identity) return identity.error();
    const auto& n = node.value().metadata;
    if (!n.parentId) return ErrorCode::Forbidden;
    TrashEntry entry{ id.value(),
                      n.spaceId,
                      c.id,
                      *n.parentId,
                      n.name,
                      std::holds_alternative<DirectoryContent>(node.value().content) ? NodeKind::Directory
                                                                                     : NodeKind::File,
                      actor.value().userId,
                      at,
                      expiry.value(),
                      {},
                      summary.value().total.nodes,
                      summary.value().total.bytes,
                      summary.value().soleCreator };
    auto parentPath = tx.nodes().findActiveDirectoryPath(n.spaceId, *n.parentId);
    if (!parentPath) return parentPath.error();
    std::vector<std::string> segments;
    for (std::size_t i = 1; i < parentPath.value().size(); ++i) segments.push_back(parentPath.value()[i].name);
    segments.push_back(n.name);
    auto original = SpacePath::parse(std::move(segments));
    if (!original) return original.error();
    valid = tx.trash().insert(entry);
    if (!valid) return valid.error();
    valid = tx.trashPaths().insert(entry.id, original.value());
    if (!valid) return valid.error();
    valid = tx.tree().detach(tree.value(), std::get<NodeCondition>(c.condition), entry);
    if (!valid) return valid.error();
    valid = event(tx, ctx, actor.value(), clock_, TreeTrashed{ entry.id, c.id });
    if (!valid) return valid.error();
    TrashView result{ identity.value(), std::move(entry), std::move(original).value() };
    valid = finish(tx, ctx, actor.value(), clock_);
    if (!valid) return valid.error();
    return result;
}
Result<void> DriveService::execute(const RequestContext& ctx, const PurgeTrashCommand& c, const Principal* batchActor) {
    auto opened = store_.beginDriveWrite();
    if (!opened) return opened.error();
    auto& tx = *opened.value();
    auto actor = requireBatchSession(tx.authorization(), ctx.credential, clock_.now(), batchActor);
    if (!actor) return actor.error();
    auto entry = visible(tx.trash(), tx.spaces(), actor.value(), c.id);
    if (!entry) return entry.error();
    auto valid = condition(c.condition, entry.value());
    if (!valid) return valid.error();
    valid = purgeTree(tx, entry.value(), clock_.now(), ctx.requestId, actor.value().userId);
    if (!valid) return valid.error();
    return finish(tx, ctx, actor.value(), clock_);
}
}  // namespace anof
