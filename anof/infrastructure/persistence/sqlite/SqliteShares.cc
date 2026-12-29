#include <anof/domain/drive/DirectoryPolicy.h>
#include <anof/infrastructure/persistence/sqlite/SqliteIdentitySql.h>
#include <anof/infrastructure/persistence/sqlite/SqliteShares.h>
#include <anof/infrastructure/persistence/sqlite/SqliteValue.h>
#include <anof/infrastructure/persistence/sqlite/internal/PasswordEncoding.h>

namespace anof::infrastructure::sqlite {
namespace {
using namespace detail;
using Statement = Result<std::unique_ptr<SqliteStatement>>;
constexpr auto columns = "SELECT id,owner,client_id,node_id,name,kind,created_at,expires_at,protected,reason,invalid_at,visits,downloads,origin FROM shares ";
std::int64_t ticks(UtcTime t) { return t.time_since_epoch().count(); }
Result<ShareInfo> decode(SqliteStatement& s) {
    auto id = readId<ShareId>(s, 0);
    auto owner = readId<UserId>(s, 1);
    auto client = readId<OperationId>(s, 2);
    auto node = readId<NodeId>(s, 3);
    auto name = s.text(4);
    auto kind = readBoolean(s, 5);
    auto created = readTime(s, 6), expires = readTime(s, 7);
    auto password = readBoolean(s, 8);
    auto reason = s.isNull(9);
    auto visits = readQuantity<ShareCount>(s, 11), downloads = readQuantity<ShareCount>(s, 12);
    auto origin = s.integer(13);
    if (!id || !owner || !client || !node || !name || !kind || !created || !expires || !password || !reason || !visits || !downloads || !origin) return ErrorCode::IntegrityError;
    ShareInfo info{ id.value(), owner.value(), client.value(), node.value(), name.value(), kind.value() ? NodeKind::File : NodeKind::Directory, created.value(), expires.value(), password.value(), {}, visits.value(), downloads.value(), origin.value() == 0 };
    if (!reason.value()) {
        auto why = s.integer(9);
        auto at = readTime(s, 10);
        if (!why || !at || why.value() < 1 || why.value() > 3) return ErrorCode::IntegrityError;
        info.invalidation = ShareInvalidation{ static_cast<ShareState>(why.value()), at.value() };
    }
    if (!info.validLifecycle()) return ErrorCode::IntegrityError;
    return info;
}
Result<std::optional<ShareInfo>> single(SqliteTransactionContext& ctx, Statement q) {
    if (!q) return q.error();
    auto r = q.value()->step();
    if (!r) return ctx.fail(r.error());
    if (!r.value()) return std::optional<ShareInfo>{};
    auto info = decode(*q.value());
    if (!info) return ctx.fail(info.error());
    return std::optional<ShareInfo>{ info.value() };
}
Result<SharedNode> projection(SqliteStatement& s) {
    auto id = readId<NodeId>(s, 0);
    auto name = s.text(1);
    auto file = readBoolean(s, 2);
    if (!id || !name || !file) return ErrorCode::IntegrityError;
    SharedNode out{ id.value(), name.value(), file.value() ? NodeKind::File : NodeKind::Directory, {} };
    if (file.value()) {
        auto size = readQuantity<FileLength>(s, 3);
        if (!size) return ErrorCode::IntegrityError;
        out.size = size.value();
    }
    return out;
}
/// 从本次请求的节点沿活动父链回到私人根。必须经过授权节点，且授权节点不能是空间根。
Result<SharedNode> scope(SqliteTransactionContext& ctx, UserId owner, NodeId root, NodeId target) {
    auto q = query(ctx, R"sql(
WITH RECURSIVE path(id,parent,space,depth) AS (
 SELECT id,parent_id,space_id,0 FROM nodes WHERE id=?1 AND trashed=0
 UNION ALL SELECT n.id,n.parent_id,n.space_id,p.depth+1 FROM path p JOIN nodes n ON n.id=p.parent
 WHERE n.space_id=p.space AND n.trashed=0 AND n.kind=0 AND p.depth<?4
)
SELECT n.id,n.name,n.kind,b.size FROM nodes n JOIN spaces s ON s.id=n.space_id
 JOIN users u ON u.id=s.owner_id LEFT JOIN blobs b ON b.id=n.blob_id
 WHERE n.id=?1 AND s.kind=0 AND u.id=?2 AND u.enabled=1 AND u.lifecycle=0 AND s.root_node_id<>?3
 AND EXISTS(SELECT 1 FROM path WHERE id=?3)
 AND EXISTS(SELECT 1 FROM path WHERE id=s.root_node_id AND parent IS NULL)
 AND (n.kind=0 OR b.state=0)
)sql",
                   { target.toString(), owner.toString(), root.toString(), std::int64_t(kMaxDirectoryDepth) });
    if (!q) return q.error();
    auto row = q.value()->step();
    if (!row) return ctx.fail(row.error());
    if (!row.value()) return ErrorCode::NotFound;
    return projection(*q.value());
}
Result<void> audit(SqliteTransactionContext& ctx, UserId owner, ShareId id, RequestId request, UtcTime at, const char* action) {
    return one(ctx, write(ctx, "INSERT INTO share_audit_events(actor_id,request_id,share_id,action,occurred_at) VALUES(?1,?2,?3,?4,?5)", { owner.toString(), request.toString(), id.toString(), action, ticks(at) }));
}
constexpr auto invalidate = "UPDATE shares SET reason=CASE WHEN expires_at<=?1 THEN 2 ELSE 1 END, invalid_at=min(expires_at,max(created_at,?1)) WHERE reason IS NULL AND ";
}  // namespace
template <class P>
Result<ShareKeyId> ShareQueries<P>::shareKeyId() {
    auto q = detail::query(ctx_, "SELECT key_id FROM share_key WHERE singleton=1");
    if (!q) return q.error();
    auto r = q.value()->step();
    if (!r) return ctx_.fail(r.error());
    if (!r.value()) return ctx_.fail(ErrorCode::IntegrityError);
    auto d = readDigest(*q.value(), 0);
    if (!d) return ctx_.fail(d.error());
    return ShareKeyId{ d.value() };
}
template <class P>
Result<std::optional<ShareInfo>> ShareQueries<P>::findShare(ShareId id) {
    return single(ctx_, detail::query(ctx_, std::string(columns) + "WHERE id=?1", { id.toString() }));
}
template <class P>
Result<std::optional<ShareInfo>> ShareQueries<P>::findShareByKey(UserId u, OperationId k) {
    return single(ctx_, detail::query(ctx_, std::string(columns) + "WHERE owner=?1 AND client_id=?2", { u.toString(), k.toString() }));
}
template <class P>
Result<std::optional<ShareCredentials>> ShareQueries<P>::credentials(ShareId id) {
    auto q = detail::query(ctx_, "SELECT s.origin,s.protected,c.digest,c.sealed,c.password_hash FROM shares s LEFT JOIN share_credentials c ON c.id=s.id WHERE s.id=?1", { id.toString() });
    if (!q) return q.error();
    auto& s = *q.value();
    auto r = s.step();
    if (!r) return ctx_.fail(r.error());
    if (!r.value()) return std::optional<ShareCredentials>{};
    auto origin = s.integer(0);
    auto password = readBoolean(s, 1);
    auto absent = s.isNull(4);
    if (!origin || !password || !absent) return ctx_.fail(ErrorCode::IntegrityError);
    if (origin.value() != 0) {
        if (!s.isNull(2).value()) return ctx_.fail(ErrorCode::IntegrityError);
        return std::optional<ShareCredentials>{};
    }
    auto d = readDigest(s, 2);
    auto sealed = s.blob(3);
    if (!d || !sealed || sealed.value().size() != 84 || sealed.value()[0] != 1 || absent.value() == password.value()) return ctx_.fail(ErrorCode::IntegrityError);
    ShareCredentials c{ { d.value() }, { std::move(sealed).value() }, {} };
    if (password.value()) {
        auto text = s.boundedTextView(4, 256);
        if (!text) return ctx_.fail(text.error());
        auto parsed = EncodedPasswordHash::parse(text.value(), limits_);
        if (!parsed || !detail::validHash(parsed.value(), limits_)) return ctx_.fail(ErrorCode::IntegrityError);
        c.password = std::move(parsed).value();
    }
    return std::optional<ShareCredentials>{ std::move(c) };
}
template <class P>
Result<Page<ShareInfo, SharePosition>> ShareQueries<P>::listShares(UserId owner, PageSize size, std::optional<SharePosition> after) {
    auto sql = std::string(columns) + "WHERE owner=?1 " + (after ? "AND created_at<=?3 AND (created_at<?3 OR id>?4) " : "") + "ORDER BY created_at DESC,id LIMIT ?2";
    auto q = after ? detail::query(ctx_, sql, { owner.toString(), size.value() + 1, ticks(after->createdAt), after->id.toString() }) : detail::query(ctx_, sql, { owner.toString(), size.value() + 1 });
    if (!q) return q.error();
    Page<ShareInfo, SharePosition> out;
    for (;;) {
        auto r = q.value()->step();
        if (!r) return ctx_.fail(r.error());
        if (!r.value()) break;
        if (out.items.size() == std::size_t(size.value())) {
            auto& last = out.items.back();
            out.next = SharePosition{ last.createdAt, last.id };
            break;
        }
        auto row = decode(*q.value());
        if (!row) return ctx_.fail(row.error());
        out.items.push_back(row.value());
    }
    return out;
}
template <class P>
Result<ShareCounts> ShareQueries<P>::shareCounts(UserId user, UtcTime now) {
    auto q = detail::query(ctx_, "SELECT (SELECT count(*) FROM shares WHERE owner=?1 AND reason IS NULL AND expires_at>?2),(SELECT count(*) FROM shares WHERE reason IS NULL AND expires_at>?2)", { user.toString(), ticks(now) });
    if (!q) return q.error();
    auto r = q.value()->step();
    if (!r) return ctx_.fail(r.error());
    auto a = readQuantity<ShareCount>(*q.value(), 0), b = readQuantity<ShareCount>(*q.value(), 1);
    if (!a || !b) return ctx_.fail(ErrorCode::IntegrityError);
    return ShareCounts{ a.value(), b.value() };
}
template <class P>
Result<SharedNode> ShareQueries<P>::resolve(ShareId id, NodeId target, UtcTime now) {
    auto row = findShare(id);
    if (!row) return row.error();
    if (!row.value() || !row.value()->linkAvailable || row.value()->createdAt > now || row.value()->state(now) != ShareState::Active) return ErrorCode::NotFound;
    return scope(ctx_, row.value()->owner, row.value()->node, target);
}
template <class P>
Result<Page<SharedNode, ChildPosition>> ShareQueries<P>::children(ShareId id, NodeId parent, UtcTime now, PageSize size, std::optional<ChildPosition> after) {
    auto node = resolve(id, parent, now);
    if (!node) return node.error();
    if (node.value().kind != NodeKind::Directory) return ErrorCode::NotFound;
    auto sql = std::string("SELECT n.id,n.name,n.kind,b.size FROM nodes n JOIN nodes p ON p.id=n.parent_id AND p.space_id=n.space_id LEFT JOIN blobs b ON b.id=n.blob_id WHERE n.parent_id=?1 AND n.trashed=0 AND (n.kind=0 OR b.state=0) ") + (after ? "AND (n.name,n.id)>(?3,?4) " : "") + "ORDER BY n.name,n.id LIMIT ?2";
    auto q = after ? detail::query(ctx_, sql, { parent.toString(), size.value() + 1, after->name, after->id.toString() }) : detail::query(ctx_, sql, { parent.toString(), size.value() + 1 });
    if (!q) return q.error();
    Page<SharedNode, ChildPosition> out;
    for (;;) {
        auto r = q.value()->step();
        if (!r) return ctx_.fail(r.error());
        if (!r.value()) break;
        if (out.items.size() == std::size_t(size.value())) {
            auto& last = out.items.back();
            out.next = ChildPosition{ last.name, last.id };
            break;
        }
        auto row = projection(*q.value());
        if (!row) return ctx_.fail(row.error());
        out.items.push_back(row.value());
    }
    return out;
}
template class ShareQueries<ShareReader>;
template class ShareQueries<ShareRepository>;
Result<void> SqliteShares::createShare(const ShareInfo& s, const ShareCredentials& c, const SharingSettings& settings, RequestId request) {
    auto node = scope(ctx_, s.owner, s.node, s.node);
    if (!node) return ctx_.fail(node.error());
    if (node.value().name != s.name || node.value().kind != s.kind) return ctx_.fail(ErrorCode::NotFound);
    auto old = findShareByKey(s.owner, s.clientShareId);
    if (!old) return old.error();
    if (old.value()) return ctx_.fail(ErrorCode::ShareKeyConflict);
    if (s.expiresAt <= s.createdAt) return ctx_.fail(ErrorCode::InvalidArgument);
    auto wholeDays = std::chrono::hours(24);
    auto maxDays = std::chrono::hours(24 * settings.maxExpirationDays.value());
    if (s.createdAt <= UtcTime::max() - maxDays && s.expiresAt > s.createdAt + maxDays) return ctx_.fail(ErrorCode::InvalidArgument);
    if (!s.validLifecycle() || !settings.valid() || (s.expiresAt - s.createdAt) % wholeDays != UtcTime::duration::zero() || s.invalidation || !s.linkAvailable || s.accessCount.value() || s.downloadCount.value() ||
        s.passwordProtected != bool(c.password) || (c.password && !detail::validHash(*c.password, limits_))) return ctx_.fail(ErrorCode::InvalidArgument);
    auto counts = shareCounts(s.owner, s.createdAt);
    if (!counts) return counts.error();
    if (counts.value().full(settings)) return ctx_.fail(ErrorCode::ShareLimitReached);
    auto row = detail::one(ctx_, detail::write(ctx_, "INSERT INTO shares(id,owner,client_id,node_id,name,kind,created_at,expires_at,protected) VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9)",
                                               { s.id.toString(), s.owner.toString(), s.clientShareId.toString(), s.node.toString(), s.name, std::int64_t(s.kind), ticks(s.createdAt), ticks(s.expiresAt), std::int64_t(s.passwordProtected) }));
    if (!row) return row;
    auto secret = detail::one(ctx_, detail::write(ctx_, "INSERT INTO share_credentials(id,digest,sealed,password_hash) VALUES(?1,?2,?3,?4)",
                                                  { s.id.toString(), detail::BlobParameter{ c.digest.bytes.data(), c.digest.bytes.size() }, detail::BlobParameter{ c.sealed.bytes.data(), c.sealed.bytes.size() }, c.password ? detail::Parameter(c.password->view()) : detail::Parameter(nullptr) }));
    if (!secret) return secret;
    return audit(ctx_, s.owner, s.id, request, s.createdAt, "share_created");
}
Result<void> SqliteShares::recordReveal(UserId owner, ShareId id, RequestId request, UtcTime now) {
    auto s = findShare(id);
    if (!s) return s.error();
    if (!s.value() || s.value()->owner != owner || !s.value()->linkAvailable) return ctx_.fail(ErrorCode::NotFound);
    return audit(ctx_, owner, id, request, now, "share_revealed");
}
Result<bool> SqliteShares::revokeShare(UserId owner, ShareId id, RequestId request, UtcTime now) {
    auto row = findShare(id);
    if (!row) return row.error();
    if (!row.value() || row.value()->owner != owner) return ctx_.fail(ErrorCode::NotFound);
    if (row.value()->invalidation) return false;
    auto changed = detail::one(ctx_, detail::write(ctx_, std::string(invalidate) + "id=?2", { ticks(now), id.toString() }));
    if (!changed) return changed.error();
    if (now >= row.value()->expiresAt) return false;
    auto event = audit(ctx_, owner, id, request, now, "share_revoked");
    if (!event) return event.error();
    return true;
}
Result<void> SqliteShares::deleteShare(UserId owner, ShareId id, RequestId request, UtcTime now) {
    auto removed = detail::write(ctx_, "DELETE FROM shares WHERE id=?1 AND owner=?2", { id.toString(), owner.toString() });
    if (!removed) return removed.error();
    if (!removed.value()) return ctx_.fail(ErrorCode::NotFound);
    return audit(ctx_, owner, id, request, now, "share_deleted");
}
Result<void> SqliteShares::revokeOwner(UserId owner, UtcTime now) {
    auto n = detail::write(ctx_, std::string(invalidate) + "owner=?2", { ticks(now), owner.toString() });
    if (!n) return n.error();
    return {};
}
Result<void> SqliteShares::revokeSubtree(NodeId root, UtcTime now) {
    auto n = detail::write(ctx_, std::string(invalidate) + R"sql(node_id IN (
WITH RECURSIVE tree(id,space,depth) AS (
SELECT id,space_id,0 FROM nodes WHERE id=?2 AND trashed=0
UNION ALL SELECT n.id,n.space_id,t.depth+1 FROM tree t JOIN nodes n ON n.parent_id=t.id
WHERE n.space_id=t.space AND n.trashed=0 AND t.depth<?3)
SELECT id FROM tree))sql",
                           { ticks(now), root.toString(), std::int64_t(kMaxDirectoryDepth) });
    if (!n) return n.error();
    return {};
}
Result<void> SqliteShares::observe(ShareId id, ShareObservation event) {
    auto field = std::string(event == ShareObservation::Visit ? "visits" : "downloads");
    auto n = detail::write(ctx_, "UPDATE shares SET " + field + "=" + field + "+1 WHERE id=?1 AND origin=0 AND " + field + "<9223372036854775807", { id.toString() });
    if (!n) return n.error();
    return {};
}
Result<std::size_t> SqliteShares::maintainShares(UtcTime now, ShareDays days, PageSize limit) {
    auto cap = std::min<std::int64_t>(100, limit.value());
    auto delta = std::chrono::hours(24 * days.value());
    std::int64_t removed = 0;
    if (now >= UtcTime::min() + delta) {
        auto n = detail::write(ctx_, "DELETE FROM shares WHERE id IN (SELECT id FROM shares WHERE invalid_at<=?1 ORDER BY invalid_at,id LIMIT ?2)", { ticks(now - delta), cap });
        if (!n) return n.error();
        removed = n.value();
    }
    auto n = detail::write(ctx_, "UPDATE shares SET reason=2,invalid_at=expires_at WHERE id IN (SELECT id FROM shares WHERE reason IS NULL AND expires_at<=?1 ORDER BY expires_at,id LIMIT ?2)", { ticks(now), cap - removed });
    if (!n) return n.error();
    return std::size_t(removed + n.value());
}
}  // namespace anof::infrastructure::sqlite
