#include <anof/application/ports/ShareMaintenance.h>
#include <anof/application/sharing/ShareService.h>
#include <anof/application/sharing/VisitorService.h>

namespace anof {
namespace {
/// 将元数据视图保持到操作返回，禁止在两次调度之间借用仓储。
template <class T, class F>
Result<T> read(MetadataStore& store, Clock& clock, const RequestContext& ctx, F fn) {
    auto view = store.beginRead();
    if (!view) return view.error();
    if (!view.value()) return ErrorCode::InternalError;
    auto actor = view.value()->authorization().requireActiveSession(ctx.credential, clock.now());
    if (!actor) return actor.error();
    auto* shares = dynamic_cast<ShareReader*>(view.value().get());
    if (!shares) return ErrorCode::InternalError;
    return fn(*view.value(), *shares, actor.value());
}
Result<Principal> verify(MetadataTransaction& tx, const RequestContext& ctx, UtcTime now, const Principal* expected) {
    auto p = tx.authorization().requireActiveSession(ctx.credential, now);
    if (!p) return p.error();
    if (expected && (expected->userId != p.value().userId || expected->authEpoch != p.value().authEpoch || expected->role != p.value().role))
        return ErrorCode::Unauthenticated;
    return p;
}
Result<void> binding(MetadataTransaction& tx, ShareRepository& repo, const ShareProtection& keys) {
    auto settings = tx.settings().get();
    if (!settings) return settings.error();
    auto key = repo.shareKeyId();
    if (!key) return key.error();
    if (!settings.value() || !ShareBinding{ settings.value()->instanceId, key.value() }.matches(keys)) return ErrorCode::IntegrityError;
    return {};
}
Result<ShareInfo> owned(ShareReader& repo, UserId owner, ShareId id) {
    auto found = repo.findShare(id);
    if (!found) return found.error();
    if (!found.value() || found.value()->owner != owner) return ErrorCode::NotFound;
    return std::move(*found.value());
}
/// 文件从父目录开始检查，目录从自身开始。不能用节点的创建者代替空间所有者。
template <class View>
Result<NodeDetails> target(View& view, UserId owner, NodeId id) {
    auto row = view.nodes().find(id);
    if (!row) return row.error();
    if (!row.value() || !row.value()->metadata.parentId) return ErrorCode::NotFound;
    auto& data = row.value()->metadata;
    auto space = view.spaces().find(data.spaceId);
    if (!space) return space.error();
    if (!space.value() || space.value()->kind != SpaceKind::Private || space.value()->ownerId != owner || space.value()->rootNodeId == id) return ErrorCode::NotFound;
    const auto parent = std::holds_alternative<DirectoryContent>(row.value()->content) ? id : *data.parentId;
    auto path = view.nodes().findActiveDirectoryPath(data.spaceId, parent);
    if (!path) return path.error();
    if (path.value().empty() || path.value().front().id != space.value()->rootNodeId || path.value().back().id != parent) return ErrorCode::NotFound;
    return std::move(*row.value());
}
}  // namespace
Result<Principal> ShareService::actor(const RequestContext& ctx) {
    return read<Principal>(store_, clock_, ctx, [](auto&, auto&, Principal p) { return p; });
}
Result<Principal> ShareService::prepare(const RequestContext& ctx, const CreateShare& cmd) {
    return read<Principal>(store_, clock_, ctx, [&](auto& view, ShareReader& repo, Principal p) -> Result<Principal> {
        auto node = target(view, p.userId, cmd.node);
        if (!node) return node.error();
        auto old = repo.findShareByKey(p.userId, cmd.clientShareId);
        if (!old) return old.error();
        if (old.value()) return ErrorCode::ShareKeyConflict;
        const auto now = clock_.now();
        auto end = shareExpiry(now, cmd.expirationDays, settings_);
        if (!end) return end.error();
        auto counts = repo.shareCounts(p.userId, now);
        if (!counts) return counts.error();
        if (counts.value().full(settings_)) return ErrorCode::ShareLimitReached;
        return p;
    });
}
Result<ShareLink> ShareService::create(const RequestContext& ctx, const CreateShare& cmd, const Principal& expected, std::optional<EncodedPasswordHash> password) {
    if (bool(cmd.password) != bool(password)) return ErrorCode::InvalidArgument;
    auto issued = keys_.issue();
    if (!issued) return issued.error();
    auto tx = store_.beginWrite();
    if (!tx) return tx.error();
    auto* repo = dynamic_cast<ShareRepository*>(tx.value().get());
    if (!repo) return ErrorCode::InternalError;
    const auto now = clock_.now();
    auto p = verify(*tx.value(), ctx, now, &expected);
    if (!p) return p.error();
    auto check = binding(*tx.value(), *repo, keys_);
    if (!check) return check.error();
    auto node = target(*tx.value(), expected.userId, cmd.node);
    if (!node) return node.error();
    auto end = shareExpiry(now, cmd.expirationDays, settings_);
    if (!end) return end.error();
    auto kind = std::holds_alternative<DirectoryContent>(node.value().content) ? NodeKind::Directory : NodeKind::File;
    auto& material = issued.value();
    ShareInfo info{ material.id, expected.userId, cmd.clientShareId, cmd.node, node.value().metadata.name, kind, now, end.value(), bool(password) };
    // 仓储在同一写事务中先查创建键再扣名额，避免并发创建时抢占最后一个名额。
    auto saved = repo->createShare(info, { material.digest, std::move(material.sealed), std::move(password) }, settings_, ctx.requestId);
    if (!saved) return saved.error();
    auto done = tx.value()->commit();
    if (!done) return done.error();
    return ShareLink{ std::move(info), std::move(material.token) };
}
Result<Page<ShareInfo, SharePosition>> ShareService::execute(const RequestContext& ctx, ListShares cmd) {
    using Rows = Page<ShareInfo, SharePosition>;
    return read<Rows>(store_, clock_, ctx, [&](auto&, ShareReader& repo, Principal p) -> Result<Rows> {
        if (bool(cmd.after) != bool(cmd.cursorOwner) || (cmd.cursorOwner && *cmd.cursorOwner != p.userId)) return ErrorCode::InvalidArgument;
        if (!cmd.clientShareId) return repo.listShares(p.userId, cmd.limit, cmd.after);
        if (cmd.after) return ErrorCode::InvalidArgument;
        auto row = repo.findShareByKey(p.userId, *cmd.clientShareId);
        if (!row) return row.error();
        Rows out;
        if (row.value()) out.items.push_back(std::move(*row.value()));
        return out;
    });
}
Result<ShareInfo> ShareService::execute(const RequestContext& ctx, GetShare cmd) {
    return read<ShareInfo>(store_, clock_, ctx, [&](auto&, ShareReader& repo, Principal p) { return owned(repo, p.userId, cmd.id); });
}
Result<ShareLink> ShareService::execute(const RequestContext& ctx, RevealShare cmd) {
    auto tx = store_.beginWrite();
    if (!tx) return tx.error();
    auto* repo = dynamic_cast<ShareRepository*>(tx.value().get());
    if (!repo) return ErrorCode::InternalError;
    auto now = clock_.now();
    auto p = verify(*tx.value(), ctx, now, nullptr);
    if (!p) return p.error();
    auto info = owned(*repo, p.value().userId, cmd.id);
    if (!info) return info.error();
    if (!info.value().linkAvailable) return ErrorCode::NotFound;
    auto check = binding(*tx.value(), *repo, keys_);
    if (!check) return check.error();
    auto c = repo->credentials(cmd.id);
    if (!c) return c.error();
    if (!c.value()) return ErrorCode::IntegrityError;
    auto secret = keys_.reveal(cmd.id, c.value()->sealed, c.value()->digest);
    if (!secret) return secret.error();
    auto event = repo->recordReveal(p.value().userId, cmd.id, ctx.requestId, now);
    if (!event) return event.error();
    auto done = tx.value()->commit();
    if (!done) return done.error();
    return ShareLink{ std::move(info).value(), std::move(secret).value() };
}
Result<void> ShareService::change(const RequestContext& ctx, ShareId id, ShareBatch::Action action, const Principal* expected) {
    auto tx = store_.beginWrite();
    if (!tx) return tx.error();
    auto* repo = dynamic_cast<ShareRepository*>(tx.value().get());
    if (!repo) return ErrorCode::InternalError;
    auto now = clock_.now();
    auto p = verify(*tx.value(), ctx, now, expected);
    if (!p) return p.error();
    if (action == ShareBatch::Action::Revoke) {
        auto result = repo->revokeShare(p.value().userId, id, ctx.requestId, now);
        if (!result) return result.error();
    } else {
        auto result = repo->deleteShare(p.value().userId, id, ctx.requestId, now);
        if (!result) return result.error();
    }
    auto committed = tx.value()->commit();
    // 只在已知提交后提前让出会话容量。未知结果仍由下次访问重新核对数据库。
    if (committed && visits_) visits_->forget(id);
    return committed;
}
Result<void> ShareService::execute(const RequestContext& ctx, RevokeShare cmd, const Principal* expected) {
    return change(ctx, cmd.id, ShareBatch::Action::Revoke, expected);
}
Result<void> ShareService::execute(const RequestContext& ctx, DeleteShareHistory cmd, const Principal* expected) {
    return change(ctx, cmd.id, ShareBatch::Action::Delete, expected);
}
Result<void> ShareService::maintain() {
    auto tx = store_.beginWrite();
    if (!tx) return tx.error();
    auto* repo = dynamic_cast<ShareRepository*>(tx.value().get());
    if (!repo) return ErrorCode::InternalError;
    auto n = repo->maintainShares(clock_.now(), settings_.shareHistoryRetentionDays, PageSize::from(100).value());
    if (!n) return n.error();
    return tx.value()->commit();
}
}  // namespace anof
