#include <anof/application/batch/BatchSession.h>
#include <anof/application/browse/BrowseService.h>
#include <anof/domain/drive/DirectoryPolicy.h>

#include <algorithm>

namespace anof {
namespace {
/// 找到空间后核实当前身份的访问范围，不能凭客户端传来的空间标识直接列举。
Result<Space> accessible(SpaceReader& spaces, const Principal& actor, SpaceId id) {
    auto found = spaces.find(id);
    if (!found) return found.error();
    if (!found.value()) return ErrorCode::NotFound;
    auto allowed = requireCreatePermission(actor, *found.value());
    if (!allowed) return allowed.error();
    return *found.value();
}

/// 先从当前快照确定实例和用户，再由具体查询补充范围、过滤条件与观察时刻。
Result<ListingBinding> binding(BrowseReadSnapshot& tx, const Principal& actor, ListingScope scope) {
    auto settings = tx.settings().get();
    if (!settings) return settings.error();
    if (!settings.value()) return ErrorCode::IntegrityError;
    return ListingBinding{ settings.value()->instanceId, actor.userId, scope, {}, {}, {}, {}, {} };
}

/// 提交前核对账户、认证代次和角色，防止会话过期后继续写入。
Result<void> finish(BrowseTransaction& tx, const RequestContext& ctx, const Principal& actor, Clock& clock) {
    auto checked = tx.authorization().requireActiveSession(ctx.credential, clock.now());
    if (!checked) return checked.error();
    if (checked.value().userId != actor.userId || checked.value().authEpoch != actor.authEpoch || checked.value().role != actor.role)
        return ErrorCode::Unauthenticated;
    return tx.commit();
}

/// 将仓储返回的定位键与本次查询绑定，末页不构造续读游标。
template <class T, class Field, class Id>
BrowsePage<T, Field, Id> bound(Page<T, ListingPosition<Id>> page, const BrowsePageCommand<Field, Id>& command, const ListingBinding& b) {
    BrowsePage<T, Field, Id> result{ std::move(page.items), {} };
    if (page.next) result.next = BoundListingCursor<Field, Id>{ b, command.order, command.size, *page.next };
    return result;
}

/// 读取回收项时核对所属空间。普通成员不能据此探测公共空间中他人删除的子树。
Result<TrashEntry> visible(TrashReader& trash, SpaceReader& spaces, const Principal& actor, TrashId id) {
    auto found = trash.find(id);
    if (!found) return found.error();
    if (!found.value()) return ErrorCode::NotFound;
    auto space = accessible(spaces, actor, found.value()->spaceId);
    if (!space) return space.error();
    if (space.value().kind == SpaceKind::Public && actor.role != UserRole::Administrator && found.value()->soleCreatorId != actor.userId)
        return ErrorCode::NotFound;
    return *found.value();
}

/// 仅为上传者组合历史视图。目标路径失效时保留任务自身的事实。
Result<UploadHistoryView> history(BrowseReadSnapshot& tx, const Principal& actor, Upload upload) {
    if (upload.userId != actor.userId) return ErrorCode::NotFound;
    auto visibility = tx.uploadHistory().visibility(actor.userId, upload.id);
    if (!visibility) return visibility.error();
    UploadTargetPath target = TargetPathUnavailable{};
    auto space = accessible(tx.spaces(), actor, upload.original.spaceId);
    if (!space && space.error().code != ErrorCode::NotFound && space.error().code != ErrorCode::Forbidden) return space.error();
    if (space) {
        // 使用可选查询识别不存在/隐藏的目标；路径查询失败会使底层快照失效，
        // 不能吞掉NotFound之后继续在同一快照富化其余行或读取实例信息。
        auto parent = tx.nodes().find(upload.target.parentId);
        if (!parent) return parent.error();
        if (parent.value() && parent.value()->metadata.spaceId == space.value().id &&
            std::holds_alternative<DirectoryContent>(parent.value()->content)) {
            auto path = tx.nodes().findActiveDirectoryPath(space.value().id, upload.target.parentId);
            if (!path) return path.error();
            auto valid = validateDirectoryParent(space.value(), upload.target.parentId, path.value());
            if (!valid) return valid.error();
            std::vector<std::string> segments;
            for (std::size_t i = 1; i < path.value().size(); ++i) segments.push_back(path.value()[i].name);
            segments.push_back(upload.target.name);
            auto parsed = SpacePath::parse(std::move(segments));
            if (!parsed) return ErrorCode::IntegrityError;
            target = std::move(parsed).value();
        }
    }
    auto identity = binding(tx, actor, ListingScope::Uploads);
    if (!identity) return identity.error();
    return UploadHistoryView{ identity.value().instance, std::move(upload), visibility.value(), std::move(target) };
}
// 为路径富化保守预留JSON转义和固定字段空间；transport仍检查最终512KiB上限。
std::size_t pathBytes(const SpacePath& path) {
    std::size_t bytes = 8192;
    for (const auto& segment : path.segments()) bytes += 6 * segment.size() + 4;
    return bytes;
}

/// 从回收记录中提取当前主排序值，供构造下一页的起点。
ListingKey trashKey(const TrashEntry& e, TrashSort field) {
    switch (field) {
    case TrashSort::Name:
        return e.originalName;
    case TrashSort::Kind:
        return std::int64_t(e.kind == NodeKind::Directory ? 0 : 1);
    case TrashSort::Size:
        return e.logicalBytes.value();
    case TrashSort::DeletedAt:
        return e.deletedAt.time_since_epoch().count();
    case TrashSort::ExpiresAt:
        return e.expiresAt.time_since_epoch().count();
    }
    return {};
}

/// 按上传列表的排序语义生成定位键，未完成项不能伪造完成时刻。
ListingKey uploadKey(const Upload& e, UploadSort field) {
    switch (field) {
    case UploadSort::Name:
        return e.target.name;
    case UploadSort::Size:
        return e.original.length.value();
    case UploadSort::Status:
        return static_cast<std::int64_t>(uploadStatusRank(e.state, e.lastError.has_value()).value());
    case UploadSort::CreatedAt:
        return e.createdAt.time_since_epoch().count();
    case UploadSort::CompletedAt:
        if (e.state == UploadState::Completed && e.terminalAt) return e.terminalAt->time_since_epoch().count();
        return {};
    }
    return {};
}
}  // namespace
Result<BrowseNodePage> BrowseService::execute(const RequestContext& ctx, const BrowseChildrenCommand& c) {
    auto opened = store_.beginBrowseRead();
    if (!opened) return opened.error();
    auto& tx = *opened.value();
    auto actor = tx.authorization().requireActiveSession(ctx.credential, clock_.now());
    if (!actor) return actor.error();
    auto b = binding(tx, actor.value(), ListingScope::Children);
    if (!b) return b.error();
    auto node = tx.nodes().find(c.parent);
    if (!node) return node.error();
    if (!node.value()) return ErrorCode::NotFound;
    auto space = accessible(tx.spaces(), actor.value(), node.value()->metadata.spaceId);
    if (!space) return space.error();
    auto path = tx.nodes().findActiveDirectoryPath(space.value().id, c.parent);
    if (!path) return path.error();
    b.value().space = space.value().id;
    b.value().parent = c.parent;
    auto window = checkedListingWindow(c, b.value());
    if (!window) return window.error();
    auto page = tx.listings().children({ actor.value(), space.value().id, c.parent, window.value(), {} });
    if (!page) return page.error();
    return bound(std::move(page).value(), c, b.value());
}
Result<BrowseNodePage> BrowseService::execute(const RequestContext& ctx, const BrowseSearchCommand& c) {
    auto opened = store_.beginBrowseRead();
    if (!opened) return opened.error();
    auto& tx = *opened.value();
    auto actor = tx.authorization().requireActiveSession(ctx.credential, clock_.now());
    if (!actor) return actor.error();
    auto b = binding(tx, actor.value(), ListingScope::Search);
    if (!b) return b.error();
    auto space = accessible(tx.spaces(), actor.value(), c.space);
    if (!space) return space.error();
    b.value().space = c.space;
    b.value().search = c.text;
    auto window = checkedListingWindow(c, b.value());
    if (!window) return window.error();
    auto page = tx.listings().search({ actor.value(), c.space, c.text, window.value(), {} });
    if (!page) return page.error();
    return bound(std::move(page).value(), c, b.value());
}
Result<BrowseUserPage> BrowseService::execute(const RequestContext& ctx, const BrowseUsersCommand& c) {
    auto opened = store_.beginBrowseRead();
    if (!opened) return opened.error();
    auto& tx = *opened.value();
    auto actor = tx.authorization().requireActiveSession(ctx.credential, clock_.now());
    if (!actor) return actor.error();
    if (actor.value().role != UserRole::Administrator) return ErrorCode::Forbidden;
    auto b = binding(tx, actor.value(), ListingScope::Users);
    if (!b) return b.error();
    auto window = checkedListingWindow(c, b.value());
    if (!window) return window.error();
    auto page = tx.listings().users({ actor.value(), window.value(), {} });
    if (!page) return page.error();
    return bound(std::move(page).value(), c, b.value());
}
Result<InviteListingPage> BrowseService::execute(const RequestContext& ctx, const BrowseInvitesCommand& c) {
    auto opened = store_.beginBrowseRead();
    if (!opened) return opened.error();
    auto& tx = *opened.value();
    auto actor = tx.authorization().requireActiveSession(ctx.credential, clock_.now());
    if (!actor) return actor.error();
    if (actor.value().role != UserRole::Administrator) return ErrorCode::Forbidden;
    auto b = binding(tx, actor.value(), ListingScope::Invites);
    if (!b) return b.error();
    b.value().inviteAsOf = c.after ? c.after->binding.inviteAsOf : std::optional<UtcTime>{ clock_.now() };
    if (!b.value().inviteAsOf) return ErrorCode::InvalidArgument;
    auto window = checkedListingWindow(c, b.value());
    if (!window) return window.error();
    auto page = tx.listings().invites({ actor.value(), window.value(), *b.value().inviteAsOf, {} });
    if (!page) return page.error();
    return InviteListingPage{ *b.value().inviteAsOf, bound(std::move(page).value(), c, b.value()) };
}
Result<BrowseTrashPage> BrowseService::execute(const RequestContext& ctx, const BrowseTrashCommand& c) {
    auto opened = store_.beginBrowseRead();
    if (!opened) return opened.error();
    auto& tx = *opened.value();
    auto actor = tx.authorization().requireActiveSession(ctx.credential, clock_.now());
    if (!actor) return actor.error();
    auto b = binding(tx, actor.value(), ListingScope::Trash);
    if (!b) return b.error();
    auto space = accessible(tx.spaces(), actor.value(), c.space);
    if (!space) return space.error();
    b.value().space = c.space;
    b.value().root = c.root;
    auto window = checkedListingWindow(c, b.value());
    if (!window) return window.error();
    auto page = tx.listings().trash({ actor.value(), c.space, c.root, window.value(), {} });
    if (!page) return page.error();
    BrowseTrashPage result;
    std::size_t bytes = 8192;
    for (auto& entry : page.value().items) {
        auto path = tx.trashPaths().originalPath(entry.id);
        if (!path) return path.error();
        const auto size = pathBytes(path.value());
        if (bytes + size > 512 * 1024) break;
        bytes += size;
        result.items.push_back({ b.value().instance, std::move(entry), std::move(path).value() });
    }
    if (!result.items.empty() && (result.items.size() != page.value().items.size() || page.value().next)) {
        const auto& last = result.items.back().entry;
        result.next = BoundListingCursor<TrashSort, TrashId>{ b.value(), c.order, c.size, { trashKey(last, c.order.field), last.id } };
    }
    return result;
}
Result<BrowseUploadPage> BrowseService::execute(const RequestContext& ctx, const BrowseUploadsCommand& c) {
    auto opened = store_.beginBrowseRead();
    if (!opened) return opened.error();
    auto& tx = *opened.value();
    auto actor = tx.authorization().requireActiveSession(ctx.credential, clock_.now());
    if (!actor) return actor.error();
    auto b = binding(tx, actor.value(), ListingScope::Uploads);
    if (!b) return b.error();
    auto window = checkedListingWindow(c, b.value());
    if (!window) return window.error();
    auto page = tx.listings().uploads({ actor.value(), window.value(), {} });
    if (!page) return page.error();
    BrowseUploadPage result;
    std::size_t bytes = 8192;
    for (auto& upload : page.value().items) {
        auto view = history(tx, actor.value(), std::move(upload));
        if (!view) return view.error();
        const auto* path = std::get_if<SpacePath>(&view.value().targetPath);
        const auto size = path ? pathBytes(*path) : 8192;
        if (bytes + size > 512 * 1024) break;
        bytes += size;
        result.items.push_back(std::move(view).value());
    }
    if (!result.items.empty() && (result.items.size() != page.value().items.size() || page.value().next)) {
        const auto& last = result.items.back().upload;
        result.next = BoundListingCursor<UploadSort, UploadId>{ b.value(), c.order, c.size, { uploadKey(last, c.order.field), last.id } };
    }
    return result;
}
Result<UploadHistoryView> BrowseService::execute(const RequestContext& ctx, const GetUploadHistoryCommand& c) {
    auto opened = store_.beginBrowseRead();
    if (!opened) return opened.error();
    auto& tx = *opened.value();
    auto actor = tx.authorization().requireActiveSession(ctx.credential, clock_.now());
    if (!actor) return actor.error();
    auto upload = tx.uploads().find(c.id);
    if (!upload) return upload.error();
    if (!upload.value()) return ErrorCode::NotFound;
    return history(tx, actor.value(), std::move(*upload.value()));
}
Result<UploadHistoryView> BrowseService::execute(const RequestContext& ctx, const FindUploadHistoryCommand& c) {
    auto opened = store_.beginBrowseRead();
    if (!opened) return opened.error();
    auto& tx = *opened.value();
    auto actor = tx.authorization().requireActiveSession(ctx.credential, clock_.now());
    if (!actor) return actor.error();
    auto upload = tx.uploads().findByClientId(actor.value().userId, c.clientUploadId);
    if (!upload) return upload.error();
    if (!upload.value()) return ErrorCode::NotFound;
    return history(tx, actor.value(), std::move(*upload.value()));
}
Result<HistoricalTrashView> BrowseService::execute(const RequestContext& ctx, const GetHistoricalTrashCommand& c) {
    auto opened = store_.beginBrowseRead();
    if (!opened) return opened.error();
    auto& tx = *opened.value();
    auto actor = tx.authorization().requireActiveSession(ctx.credential, clock_.now());
    if (!actor) return actor.error();
    auto b = binding(tx, actor.value(), ListingScope::Trash);
    if (!b) return b.error();
    auto entry = visible(tx.trash(), tx.spaces(), actor.value(), c.id);
    if (!entry) return entry.error();
    auto path = tx.trashPaths().originalPath(c.id);
    if (!path) return path.error();
    return HistoricalTrashView{ b.value().instance, std::move(entry).value(), std::move(path).value() };
}
Result<UploadHistoryVisibility> BrowseService::execute(const RequestContext& ctx, const HideUploadHistoryCommand& c) {
    auto opened = store_.beginBrowseWrite();
    if (!opened) return opened.error();
    auto& tx = *opened.value();
    auto actor = tx.authorization().requireActiveSession(ctx.credential, clock_.now());
    if (!actor) return actor.error();
    auto before = tx.uploadHistory().visibility(actor.value().userId, c.id);
    if (!before) return before.error();
    // 重复请求不追加审计、不推进时间；仍复验身份并结束事务。
    auto result = before;
    if (!before.value().hiddenAt) {
        auto upload = tx.uploads().find(c.id);
        if (!upload) return upload.error();
        if (!upload.value()) return ErrorCode::NotFound;
        if (!upload.value()->terminalAt) return ErrorCode::UploadStateConflict;
        const auto at = std::max(clock_.now(), *upload.value()->terminalAt);
        result = tx.uploadHistory().hide(actor.value().userId, c.id, at);
        if (!result) return result.error();
        auto audit = tx.browseAudit().append({ ctx.requestId, actor.value().userId, c.id, at });
        if (!audit) return audit.error();
    }
    auto committed = finish(tx, ctx, actor.value(), clock_);
    if (!committed) return committed.error();
    return result;
}
Result<NodeDetails> BrowseService::execute(const RequestContext& ctx, const RestoreOriginalPathCommand& c, const Principal* batchActor) {
    auto opened = store_.beginBrowseWrite();
    if (!opened) return opened.error();
    auto& tx = *opened.value();
    auto actor = requireBatchSession(tx.authorization(), ctx.credential, clock_.now(), batchActor);
    if (!actor) return actor.error();
    auto entry = visible(tx.trash(), tx.spaces(), actor.value(), c.id);
    if (!entry) return entry.error();
    const auto* expected = std::get_if<TrashCondition>(&c.expected);
    if (!expected || expected->id != c.id || expected->revision != entry.value().revision) return ErrorCode::PreconditionFailed;
    auto space = accessible(tx.spaces(), actor.value(), entry.value().spaceId);
    if (!space) return space.error();
    auto original = tx.trashPaths().originalPath(c.id);
    if (!original) return original.error();
    const auto& names = original.value().segments();
    if (names.empty() || names.back() != entry.value().originalName) return ErrorCode::IntegrityError;
    auto tree = tx.tree().trashSubtree(c.id, {});
    if (!tree) return tree.error();
    auto summary = summarizeTree(tree.value());
    if (!summary) return summary.error();
    auto root = std::find_if(tree.value().members.begin(), tree.value().members.end(),
                             [&](const auto& n) { return n.node.metadata.id == entry.value().rootNodeId; });
    if (root == tree.value().members.end()) return ErrorCode::IntegrityError;
    auto scopes = directoryQuotaScopes(actor.value(), space.value());
    if (!scopes) return scopes.error();
    auto parent = space.value().rootNodeId;
    const auto at = std::max(clock_.now(), std::max(entry.value().deletedAt, summary.value().latestEvent));
    for (std::size_t i = 0; i + 1 < names.size(); ++i) {
        auto child = tx.trashPaths().activeChild(space.value().id, parent, names[i]);
        if (!child) return child.error();
        if (child.value()) {
            if (!std::holds_alternative<DirectoryContent>(child.value()->content)) return ErrorCode::ParentNotDirectory;
            parent = child.value()->metadata.id;
            continue;
        }
        auto path = tx.nodes().findActiveDirectoryPath(space.value().id, parent);
        if (!path) return path.error();
        auto valid = validateDirectoryParent(space.value(), parent, path.value());
        if (!valid) return valid.error();
        const QuotaDelta delta{ ByteCount{}, NodeCount::from(1).value() };
        for (const auto& scope : scopes.value()) {
            valid = tx.quotas().chargeUsed(scope, delta);
            if (!valid) return valid.error();
        }
        valid = tx.nodeAccounting().chargeUsed(delta.nodes);
        if (!valid) return valid.error();
        auto id = nodes_.next();
        if (!id) return id.error();
        auto created = tx.nodes().insertDirectory({ id.value(), space.value().id, parent, names[i], actor.value().userId, at });
        if (!created) return created.error();
        auto rev = tx.nodes().advanceRevision(parent, path.value().back().revision, at);
        if (!rev) return rev.error();
        valid = tx.directoryAudit().append({ actor.value().userId, space.value().id, id.value(), parent, ctx.requestId, at });
        if (!valid) return valid.error();
        parent = id.value();
    }
    auto path = tx.nodes().findActiveDirectoryPath(space.value().id, parent);
    if (!path) return path.error();
    auto valid = validateTreeDestination(tree.value(), path.value());
    if (!valid) return valid.error();
    auto restored = tx.tree().restore({ tree.value(), { root->node.metadata.id, root->node.metadata.revision }, parent, names.back(), at }, *expected);
    if (!restored) return restored.error();
    valid = tx.trash().erase(*expected);
    if (!valid) return valid.error();
    valid = tx.driveAudit().append({ ctx.requestId, at, actor.value().userId, TreeRestored{ c.id, entry.value().rootNodeId } });
    if (!valid) return valid.error();
    valid = finish(tx, ctx, actor.value(), clock_);
    if (!valid) return valid.error();
    return std::move(restored).value();
}
}  // namespace anof
