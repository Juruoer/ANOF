#include <anof/application/ports/ShareMaintenance.h>
#include <anof/application/sharing/VisitorService.h>

namespace anof {
namespace {
Result<std::optional<UserId>> viewer(MetadataReadSnapshot& read, const VisitorContext& ctx, UtcTime now) {
    if (!ctx.account) return std::optional<UserId>{};
    auto actor = read.authorization().requireActiveSession(*ctx.account, now);
    if (!actor) return actor.error();
    return std::optional<UserId>{ actor.value().userId };
}
Result<ShareReader*> bound(MetadataReadSnapshot& read, const ShareProtection& key) {
    auto* repo = dynamic_cast<ShareReader*>(&read);
    if (!repo) return ErrorCode::InternalError;
    auto cfg = read.settings().get();
    if (!cfg) return cfg.error();
    auto id = repo->shareKeyId();
    if (!id) return id.error();
    if (!cfg.value() || !ShareBinding{ cfg.value()->instanceId, id.value() }.matches(key)) return ErrorCode::IntegrityError;
    return repo;
}
struct Link {
    VisitPreparation snapshot;
    SharedNode root;
    UtcTime deadline;
};
/// 未证明持有链接前，错误不能披露密码保护状态。
Result<Link> link(MetadataReadSnapshot& read, const ShareProtection& keys, const VisitorContext& ctx, const OpenShare& cmd, UtcTime now, VisitMinutes lifetime) {
    auto user = viewer(read, ctx, now);
    if (!user) return user.error();
    auto repo = bound(read, keys);
    if (!repo) return repo.error();
    auto info = repo.value()->findShare(cmd.id);
    if (!info) return info.error();
    if (!info.value() || info.value()->state(now) != ShareState::Active) return ErrorCode::NotFound;
    auto credentials = repo.value()->credentials(cmd.id);
    if (!credentials) return credentials.error();
    if (!credentials.value()) return ErrorCode::NotFound;
    auto& c = *credentials.value();
    auto match = keys.matches(cmd.token, c.digest);
    if (!match) return match.error();
    if (!match.value()) return ErrorCode::NotFound;
    auto root = repo.value()->resolve(cmd.id, info.value()->node, now);
    if (!root) return root.error();
    if (info.value()->passwordProtected != bool(c.password)) return ErrorCode::IntegrityError;
    if (c.password && !cmd.password) return ErrorCode::SharePasswordRequired;
    if (!c.password && cmd.password) return ErrorCode::InvalidArgument;
    auto expires = visitExpiry(*info.value(), now, lifetime);
    if (!expires) return expires.error();
    return Link{ { user.value(), c.digest, std::move(c.password) }, std::move(root).value(), expires.value() };
}
}  // namespace

Result<void> VisitSessions::insert(VisitDigest digest, ShareId id, UtcTime now, UtcTime expires) {
    if (expires <= now) return ErrorCode::NotFound;
    std::size_t count = 0;
    for (auto it = rows_.begin(); it != rows_.end();) {
        if (it->second.expires <= now)
            it = rows_.erase(it);
        else {
            if (it->second.share == id) ++count;
            ++it;
        }
    }
    if (rows_.size() >= 4096 || count >= 128) return ErrorCode::SessionLimitReached;
    if (!rows_.emplace(digest.bytes, Session{ id, expires }).second) return ErrorCode::InternalError;
    return {};
}
void VisitSessions::forget(ShareId id) {
    for (auto it = rows_.begin(); it != rows_.end();) {
        if (it->second.share == id)
            it = rows_.erase(it);
        else
            ++it;
    }
}
Result<UtcTime> VisitSessions::deadline(VisitDigest digest, ShareId id, UtcTime now) const {
    auto it = rows_.find(digest.bytes);
    if (it == rows_.end() || it->second.share != id || it->second.expires <= now) return ErrorCode::NotFound;
    return it->second.expires;
}
Result<VisitPreparation> VisitorService::prepare(const VisitorContext& ctx, const OpenShare& cmd) {
    auto read = store_.beginRead();
    if (!read) return read.error();
    auto value = link(*read.value(), keys_, ctx, cmd, clock_.now(), settings_.accessSessionLifetimeMinutes);
    if (!value) return value.error();
    return std::move(value.value().snapshot);
}
Result<ShareGrant> VisitorService::grant(const VisitorContext& ctx, const OpenShare& cmd, const VisitPreparation& prior, bool verified) {
    auto read = store_.beginRead();
    if (!read) return read.error();
    const auto now = clock_.now();
    auto value = link(*read.value(), keys_, ctx, cmd, now, settings_.accessSessionLifetimeMinutes);
    if (!value) return value.error();
    auto& current = value.value().snapshot;
    if (current.viewer != prior.viewer) return ErrorCode::Unauthenticated;
    if (current.digest.bytes != prior.digest.bytes || bool(current.password) != bool(prior.password) ||
        (current.password && current.password->view() != prior.password->view())) return ErrorCode::NotFound;
    if (current.password && !verified) return ErrorCode::SharePasswordInvalid;
    auto issued = keys_.issueVisit();
    if (!issued) return issued.error();
    auto inserted = sessions_.insert(issued.value().digest, cmd.id, now, value.value().deadline);
    if (!inserted) return inserted.error();
    return ShareGrant{ { bool(current.viewer), std::move(value.value().root), value.value().deadline }, std::move(issued.value().token) };
}
Result<Viewer> VisitorService::authenticate(MetadataReadSnapshot& read, const VisitorContext& ctx, const ShareAccess& access, UtcTime now) {
    auto user = viewer(read, ctx, now);
    if (!user) return user.error();
    auto repo = bound(read, keys_);
    if (!repo) return repo.error();
    auto digest = keys_.visitDigest(access.token);
    if (!digest) return digest.error();
    auto expires = sessions_.deadline(digest.value(), access.id, now);
    if (!expires) return expires.error();
    return Viewer{ user.value(), expires.value() };
}
Result<ShareVisit> VisitorService::execute(const VisitorContext& ctx, const ShareAccess& access) {
    auto read = store_.beginRead();
    if (!read) return read.error();
    const auto now = clock_.now();
    auto user = authenticate(*read.value(), ctx, access, now);
    if (!user) return user.error();
    auto& repo = dynamic_cast<ShareReader&>(*read.value());
    auto row = repo.findShare(access.id);
    if (!row) return row.error();
    if (!row.value()) return ErrorCode::NotFound;
    auto root = repo.resolve(access.id, row.value()->node, now);
    if (!root) return root.error();
    return ShareVisit{ bool(user.value().user), std::move(root).value(), user.value().expires };
}
Result<Page<SharedNode, ChildPosition>> VisitorService::execute(const VisitorContext& ctx, const ListSharedChildren& cmd) {
    auto read = store_.beginRead();
    if (!read) return read.error();
    const auto now = clock_.now();
    auto user = authenticate(*read.value(), ctx, cmd.access, now);
    if (!user) return user.error();
    return dynamic_cast<ShareReader&>(*read.value()).children(cmd.access.id, cmd.parent, now, cmd.limit, cmd.after);
}
Result<void> observeShare(MetadataStore& store, ShareId id, ShareObservation event) {
    auto tx = store.beginWrite();
    if (!tx) return tx.error();
    auto* repo = dynamic_cast<ShareRepository*>(tx.value().get());
    if (!repo) return ErrorCode::InternalError;
    auto status = repo->observe(id, event);
    if (!status) return status.error();
    return tx.value()->commit();
}
}  // namespace anof
