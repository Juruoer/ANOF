#include <anof/infrastructure/persistence/sqlite/SqliteBrowseRepositories.h>
#include <anof/infrastructure/persistence/sqlite/SqliteIdentitySql.h>
#include <anof/infrastructure/persistence/sqlite/SqliteNodeRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteValue.h>

#include <nlohmann/json.hpp>

namespace anof::infrastructure::sqlite {
Result<UploadHistoryVisibility> SqliteUploadHistoryRepository::visibility(UserId user, UploadId id) {
    auto q = detail::query(context_,
                           "SELECT v.hidden_at,u.state,u.terminal_at FROM uploads u LEFT JOIN upload_history_visibility v ON v.upload_id=u.id WHERE u.id=?1 AND u.user_id=?2",
                           { id.toString(), user.toString() });
    if (!q) return q.error();
    auto row = q.value()->step();
    if (!row) return context_.fail(row.error());
    if (!row.value()) return context_.fail(ErrorCode::NotFound);
    auto nil = q.value()->isNull(0);
    if (!nil) return context_.fail(nil.error());
    UploadHistoryVisibility out{ id, {} };
    if (!nil.value()) {
        auto at = readTime(*q.value(), 0);
        auto state = q.value()->integer(1);
        auto terminal = readTime(*q.value(), 2);
        if (!at || !state || state.value() < 5 || state.value() > 8 || !terminal || at.value() < terminal.value())
            return context_.fail(ErrorCode::IntegrityError);
        out.hiddenAt = at.value();
    }
    return out;
}
Result<UploadHistoryVisibility> SqliteUploadHistoryRepository::hide(UserId user, UploadId id, UtcTime at) {
    auto current = visibility(user, id);
    if (!current) return current.error();
    if (current.value().hiddenAt) return current;
    auto q = detail::query(context_, "SELECT state,terminal_at FROM uploads WHERE id=?1 AND user_id=?2", { id.toString(), user.toString() });
    if (!q) return q.error();
    auto row = q.value()->step();
    if (!row) return context_.fail(row.error());
    if (!row.value()) return context_.fail(ErrorCode::NotFound);
    auto state = q.value()->integer(0);
    if (!state) return context_.fail(state.error());
    if (state.value() < 5 || state.value() > 8) return context_.fail(ErrorCode::UploadStateConflict);
    auto terminal = readTime(*q.value(), 1);
    if (!terminal) return context_.fail(terminal.error());
    if (at < terminal.value()) return context_.fail(ErrorCode::InvalidArgument);
    auto written = detail::one(context_, detail::write(context_,
                                                       "INSERT INTO upload_history_visibility(upload_id,hidden_at) VALUES(?1,?2)", { id.toString(), at.time_since_epoch().count() }));
    if (!written) return written.error();
    return UploadHistoryVisibility{ id, at };
}
Result<SpacePath> SqliteTrashPathRepository::originalPath(TrashId id) {
    auto q = detail::query(context_, "SELECT p.segments,t.original_name FROM trash_entries t LEFT JOIN trash_paths p ON p.trash_id=t.id WHERE t.id=?1", { id.toString() });
    if (!q) return q.error();
    auto row = q.value()->step();
    if (!row) return context_.fail(row.error());
    if (!row.value()) return context_.fail(ErrorCode::NotFound);
    auto text = q.value()->boundedTextView(0, 196865);
    auto name = q.value()->text(1);
    if (!text || !name) return context_.fail(ErrorCode::IntegrityError);
    try {
        auto json = nlohmann::json::parse(text.value());
        if (!json.is_array() || json.empty() || json.size() > kMaxDirectoryDepth) return context_.fail(ErrorCode::IntegrityError);
        auto path = SpacePath::parse(json.get<std::vector<std::string>>());
        if (!path || path.value().segments().back() != name.value()) return context_.fail(ErrorCode::IntegrityError);
        return path;
    } catch (const nlohmann::json::exception&) {
        return context_.fail(ErrorCode::IntegrityError);
    }
}
Result<void> SqliteTrashPathRepository::insert(TrashId id, const SpacePath& path) {
    auto valid = SpacePath::parse(path.segments());
    if (!valid || path.segments().empty()) return context_.fail(ErrorCode::InvalidArgument);
    auto q = detail::query(context_, "SELECT original_name FROM trash_entries WHERE id=?1", { id.toString() });
    if (!q) return q.error();
    auto row = q.value()->step();
    if (!row) return context_.fail(row.error());
    if (!row.value()) return context_.fail(ErrorCode::NotFound);
    auto name = q.value()->text(0);
    if (!name) return context_.fail(name.error());
    if (name.value() != path.segments().back()) return context_.fail(ErrorCode::InvalidArgument);
    const auto text = nlohmann::json(path.segments()).dump();
    return detail::one(context_, detail::write(context_, "INSERT INTO trash_paths(trash_id,segments) VALUES(?1,?2)", { id.toString(), text }));
}
Result<std::optional<NodeDetails>> SqliteTrashPathRepository::activeChild(SpaceId space, NodeId parent, std::string_view name) {
    if (!validateDirectoryName(name)) return context_.fail(ErrorCode::InvalidArgument);
    SqliteNodeRepository nodes(context_);
    auto path = nodes.findActiveDirectoryPath(space, parent);
    if (!path) return path.error();
    auto q = detail::query(context_, "SELECT id FROM nodes WHERE space_id=?1 AND parent_id=?2 AND name=?3 COLLATE BINARY AND trashed=0", { space.toString(), parent.toString(), name });
    if (!q) return q.error();
    auto row = q.value()->step();
    if (!row) return context_.fail(row.error());
    if (!row.value()) return std::optional<NodeDetails>{};
    auto id = readId<NodeId>(*q.value(), 0);
    if (!id) return context_.fail(id.error());
    return nodes.find(id.value());
}
Result<void> SqliteBrowseAuditRepository::append(const UploadHistoryHiddenEvent& e) {
    return detail::one(context_, detail::write(context_,
                                               "INSERT INTO browse_audit_events(request_id,actor_id,upload_id,occurred_at) "
                                               "SELECT ?1,?2,?3,?4 WHERE EXISTS(SELECT 1 FROM upload_history_visibility v JOIN uploads u ON u.id=v.upload_id "
                                               "WHERE u.id=?3 AND u.user_id=?2 AND v.hidden_at=?4) AND NOT EXISTS(SELECT 1 FROM browse_audit_events WHERE upload_id=?3)",
                                               { e.requestId.toString(), e.actor.toString(), e.upload.toString(), e.occurredAt.time_since_epoch().count() }));
}
}  // namespace anof::infrastructure::sqlite
