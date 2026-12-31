#include <anof/application/batch/BatchSession.h>
#include <anof/application/drive/CopyNode.h>
#include <anof/application/sharing/SaveSharedBatch.h>
#include <anof/domain/drive/DirectoryPolicy.h>

namespace anof {
namespace {
/// 仅在创建它的事务内有效。根单独校验，区分整条分享失效与某个子项移出范围。
struct Access {
    Principal actor;
    ShareReader& shares;
    UtcTime deadline;
};

template <class View>
Result<Access> authorize(View& view, VisitorService& visits, const RequestContext& ctx,
                         const ShareAccess& access, UtcTime now, const Principal* initial) {
    auto actor = requireBatchSession(view.authorization(), ctx.credential, now, initial);
    if (!actor) return actor.error();
    auto* shares = dynamic_cast<ShareReader*>(&view);
    if (!shares) return ErrorCode::InternalError;
    auto expires = visits.validateAccess(view.settings(), *shares, access, now);
    if (!expires) return expires.error();
    auto row = shares->findShare(access.id);
    if (!row) return row.error();
    if (!row.value()) return ErrorCode::NotFound;
    auto root = shares->resolve(access.id, row.value()->node, now);
    if (!root) return root.error();
    return Access{ actor.value(), *shares, std::min(expires.value(), row.value()->expiresAt) };
}

struct Destination {
    Space space;
    DirectoryPath path;
};

/// 即使分享者和接收者是同一人，也只允许写入本人的活动个人目录。
template <class View>
Result<Destination> destination(View& view, const Principal& actor, NodeId parent) {
    auto node = view.nodes().find(parent);
    if (!node) return node.error();
    if (!node.value()) return ErrorCode::NotFound;
    auto space = view.spaces().find(node.value()->metadata.spaceId);
    if (!space) return space.error();
    if (!space.value()) return ErrorCode::NotFound;
    auto allowed = requireCreatePermission(actor, *space.value());
    if (!allowed) return allowed.error();
    if (space.value()->kind != SpaceKind::Private) return ErrorCode::Forbidden;
    auto path = view.nodes().findActiveDirectoryPath(space.value()->id, parent);
    if (!path) return path.error();
    // 深度不足属于逐项拒绝，预检先验证目标有效性。
    auto valid = validateDirectoryParent(*space.value(), parent, path.value());
    if (!valid && valid.error().code != ErrorCode::DepthLimitExceeded) return valid.error();
    return Destination{ *space.value(), std::move(path).value() };
}

/// 先用祖先链排除嵌套选择，再展开树，避免把重叠误判成节点超限。
Result<NodeDetails> source(NodeReader& nodes, NodeId id, const DirectoryPath& target,
                           const std::set<NodeId>& selected, const std::set<NodeId>& copied) {
    auto node = nodes.find(id);
    if (!node) return node.error();
    if (!node.value() || !node.value()->metadata.parentId) return ErrorCode::IntegrityError;
    const auto& meta = node.value()->metadata;
    for (const auto& p : target)
        if (p.id == id) return ErrorCode::DirectoryCycle;
    auto path = nodes.findActiveDirectoryPath(meta.spaceId, *meta.parentId);
    if (!path) return path.error();
    for (const auto& p : path.value())
        if (selected.count(p.id) || copied.count(p.id)) return ErrorCode::Conflict;
    return std::move(*node.value());
}
}  // namespace

SaveSharedBatch::SaveSharedBatch(RequestContext context, SaveSharedNodes command)
    : context_(context), command_(std::move(command)), progress_(command_.targets.items().size()) {
    for (const auto& target : command_.targets.items()) selected_.insert(target.id);
}

Result<void> SaveSharedBatch::prepare(DriveMetadataStore& store, VisitorService& visits, Clock& clock) {
    if (actor_) return ErrorCode::InvalidArgument;
    auto keepGoing = [&] {
        return progress_.begin(command_.targets, command_.stop, BatchProgress<NodeId>::Clock::now());
    };
    if (!keepGoing()) return {};
    auto read = store.beginDriveRead();
    if (!read) return read.error();
    auto& view = *read.value();
    const auto now = clock.now();
    auto access = authorize(view, visits, context_, command_.access, now, nullptr);
    if (!access) return access.error();
    for (const auto& item : command_.targets.items()) {
        if (!keepGoing()) return {};
        auto visible = access.value().shares.resolve(command_.access.id, item.id, now);
        if (!visible) return visible.error();
    }
    auto dest = destination(view, access.value().actor, command_.parent);
    if (!dest) return dest.error();
    for (const auto& item : command_.targets.items()) {
        if (!keepGoing()) return {};
        auto node = source(view.nodes(), item.id, dest.value().path, selected_, copied_);
        if (!node) return node.error().code == ErrorCode::Conflict ? ErrorCode::InvalidArgument : node.error().code;
    }
    ShareSaveBudget total;
    for (const auto& item : command_.targets.items()) {
        if (!keepGoing()) return {};
        auto tree = total.read(view.tree(), item.id);
        if (!tree) return tree.error();
        auto used = total.charge(tree.value().members.size());
        if (!used) return used.error();
    }
    actor_ = access.value().actor;
    return {};
}

Result<NodeId> SaveSharedBatch::save(DriveMetadataStore& store, VisitorService& visits, Clock& clock,
                                     NodeIdGenerator& ids, bool& missingItem) {
    auto write = store.beginDriveWrite();
    if (!write) return write.error();
    auto& tx = *write.value();
    const auto now = clock.now();
    auto access = authorize(tx, visits, context_, command_.access, now, &*actor_);
    if (!access) return access.error();
    auto dest = destination(tx, *actor_, command_.parent);
    if (!dest) return dest.error();
    const auto id = command_.targets.items()[progress_.size()].id;
    auto visible = access.value().shares.resolve(command_.access.id, id, now);
    if (!visible) {
        missingItem = visible.error().code == ErrorCode::NotFound;
        return visible.error();
    }
    auto node = source(tx.nodes(), id, dest.value().path, selected_, copied_);
    if (!node) return node.error();
    auto tree = budget_.read(tx.tree(), id);
    if (!tree) return tree.error();
    std::set<NodeId> additions;
    for (const auto& member : tree.value().members) {
        auto child = member.node.metadata.id;
        if ((child != id && selected_.count(child)) || copied_.count(child)) return ErrorCode::Conflict;
        additions.insert(child);
    }
    auto valid = validateDirectoryParent(dest.value().space, command_.parent, dest.value().path);
    if (!valid) return valid.error();
    auto next = budget_;
    auto charged = next.charge(tree.value().members.size());
    if (!charged) return charged.error();
    std::optional<TreeSnapshot> directory;
    if (std::holds_alternative<DirectoryContent>(node.value().content)) directory.emplace(std::move(tree).value());
    auto& meta = node.value().metadata;
    CopyNodeCommand copy{ id, NodeCondition{ id, meta.revision }, dest.value().space.id, command_.parent, meta.name };
    std::vector<NodeId> created;
    auto result = copyAuthorizedNode(tx, context_, *actor_, copy, dest.value().space, dest.value().path,
                                     std::move(directory), ids, clock, created);
    if (!result) return result.error();
    // 提交后不能再为批次状态分配内存，否则异常可能丢失已经确定的成功回执。
    additions.insert(created.begin(), created.end());
    const auto end = clock.now();
    auto current = requireBatchSession(tx.authorization(), context_.credential, end, &*actor_);
    if (!current) return current.error();
    if (end >= access.value().deadline) return ErrorCode::NotFound;
    auto confirmed = access.value().shares.resolve(command_.access.id, id, end);
    if (!confirmed) return confirmed.error();
    auto committed = tx.commit();
    if (!committed) return committed.error();
    copied_.merge(additions);
    budget_ = next;
    return result.value().metadata.id;
}

bool SaveSharedBatch::step(DriveMetadataStore& store, VisitorService& visits, Clock& clock, NodeIdGenerator& ids) {
    if (!progress_.begin(command_.targets, command_.stop, BatchProgress<NodeId>::Clock::now())) return false;
    if (!actor_) {
        progress_.stop(command_.targets, BatchStop::ServiceUnavailable);
        return false;
    }
    bool missingItem = false;
    auto result = save(store, visits, clock, ids, missingItem);
    if (result) {
        progress_.record(command_.targets, result);
        return false;
    }
    // 通用批次已处理提交未知、账户失效与存储故障。分享另需区分单项不可见和公共授权失效。
    auto code = result.error().code;
    if (code == ErrorCode::PreconditionFailed) code = ErrorCode::Conflict;
    progress_.record(command_.targets, code);
    if (code == ErrorCode::TreeLimitExceeded)
        progress_.stop(command_.targets, BatchStop::BudgetExceeded);
    else if (code == ErrorCode::QueryLimitExceeded)
        progress_.stop(command_.targets, BatchStop::ServiceUnavailable);
    else if ((code == ErrorCode::NotFound && !missingItem) || code == ErrorCode::Forbidden ||
             code == ErrorCode::ParentNotDirectory || code == ErrorCode::Conflict || code == ErrorCode::DirectoryCycle)
        progress_.stop(command_.targets, BatchStop::AuthorizationChanged);
    return code == ErrorCode::CommitOutcomeUnknown;
}

void SaveSharedBatch::failedDispatch(bool started) {
    if (started && !complete()) progress_.record(command_.targets, ErrorCode::CommitOutcomeUnknown);
    progress_.stop(command_.targets, BatchStop::ServiceUnavailable);
}
}  // namespace anof
