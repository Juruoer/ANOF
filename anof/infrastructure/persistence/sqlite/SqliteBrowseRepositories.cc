#include <anof/infrastructure/persistence/sqlite/SqliteBrowseRepositories.h>
#include <anof/infrastructure/persistence/sqlite/SqliteIdentitySql.h>
#include <anof/infrastructure/persistence/sqlite/SqliteNodeRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteValue.h>

#include <nlohmann/json.hpp>

namespace anof::infrastructure::sqlite {
Result<SpacePath> SqliteTrashPathRepository::originalPath(TrashId id) {
    auto q = detail::query(
        context_,
        "SELECT p.segments,t.original_name FROM trash_entries t LEFT JOIN trash_paths p ON p.trash_id=t.id WHERE t.id=?1",
        { id.toString() });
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
    // 原父目录以后可能改名或消失。保存删除时的全部分段，恢复时只用当前树检查目标占用。
    const auto text = nlohmann::json(path.segments()).dump();
    return detail::one(context_, detail::write(context_, "INSERT INTO trash_paths(trash_id,segments) VALUES(?1,?2)", { id.toString(), text }));
}
Result<std::optional<NodeDetails>> SqliteTrashPathRepository::activeChild(SpaceId space, NodeId parent, std::string_view name) {
    if (!validateDirectoryName(name)) return context_.fail(ErrorCode::InvalidArgument);
    SqliteNodeRepository nodes(context_);
    auto path = nodes.findActiveDirectoryPath(space, parent);
    if (!path) return path.error();
    auto q = detail::query(
        context_, "SELECT id FROM nodes WHERE space_id=?1 AND parent_id=?2 AND name=?3 COLLATE BINARY AND trashed=0",
        { space.toString(), parent.toString(), name });
    if (!q) return q.error();
    auto row = q.value()->step();
    if (!row) return context_.fail(row.error());
    if (!row.value()) return std::optional<NodeDetails>{};
    auto id = readId<NodeId>(*q.value(), 0);
    if (!id) return context_.fail(id.error());
    return nodes.find(id.value());
}
}  // namespace anof::infrastructure::sqlite
