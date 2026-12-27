#include <anof/infrastructure/persistence/sqlite/SqliteInviteRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteListingReader.h>
#include <anof/infrastructure/persistence/sqlite/SqliteNodeRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteQueryBudget.h>
#include <anof/infrastructure/persistence/sqlite/SqliteSpaceRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteStatement.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTrashRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteUploadRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteUserRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteValue.h>

namespace anof::infrastructure::sqlite {
namespace {
/// 持有查询参数，空值与空字符串采用不同的游标比较规则。
using Parameter = std::variant<std::monostate, std::string, std::int64_t>;
/// 将固定查询结构与待绑定值分开，排序键只能来自支持的字段。
struct Query {
    std::string from;
    std::string filter;
    std::vector<Parameter> parameters;
    std::string key;
    bool text = false;
    bool nullFirst = false;
    std::string match;
    bool nullable = false;
};
/// 按生成顺序绑定参数，返回的语句借用当前事务连接。
Result<std::unique_ptr<SqliteStatement>> prepare(SqliteTransactionContext& c, const std::string& sql, const std::vector<Parameter>& parameters) {
    auto ready = c.requireOpen();
    if (!ready) return ready.error();
    auto q = SqliteStatement::prepare(c.connection(), sql);
    if (!q) return c.fail(q.error());
    int index = 0;
    for (const auto& p : parameters) {
        ++index;
        Result<void> bound;
        if (auto text = std::get_if<std::string>(&p))
            bound = q.value()->bindText(index, *text);
        else if (auto n = std::get_if<std::int64_t>(&p))
            bound = q.value()->bindInt64(index, *n);
        else
            bound = q.value()->bindNull(index);
        if (!bound) return c.fail(bound.error());
    }
    return std::move(q).value();
}
/// 在形成候选集前核对请求主体能否访问目标空间。
Result<Space> authorizedSpace(SqliteTransactionContext& c, const Principal& actor, SpaceId id) {
    SqliteSpaceRepository spaces(c);
    auto space = spaces.find(id);
    if (!space) return space.error();
    if (!space.value() || (space.value()->kind == SpaceKind::Private && space.value()->ownerId != actor.userId))
        return c.fail(ErrorCode::NotFound);
    return *space.value();
}
/// 在同一预算内检查候选集并分页，find 按选中身份从当前快照回读结果。
template <class Item, class Field, class Id, class Find>
Result<Page<Item, ListingPosition<Id>>> page(SqliteTransactionContext& c, Query query,
                                             const ListingWindow<Field, Id>& window, QueryBudget budget, Find find) {
    auto valid = validateListingWindow(window);
    if (!valid || !validateQueryBudget(budget)) return c.fail(ErrorCode::InvalidArgument);
    detail::QueryGuard guard(c.connection(), budget);
    // 先计授权候选集，字面名称匹配与seek不能绕过候选上限。
    auto count = prepare(c,
                         "SELECT count(*) FROM (SELECT t.id FROM " + query.from + " WHERE " + query.filter + " LIMIT " +
                             std::to_string(budget.candidates + 1) + ")",
                         query.parameters);
    if (!count) return c.fail(guard.error(count.error()));
    auto row = count.value()->step();
    if (!row) return c.fail(guard.error(row.error()));
    auto n = row.value() ? count.value()->integer(0) : Result<std::int64_t>(ErrorCode::IntegrityError);
    if (!n) return c.fail(n.error());
    if (n.value() > static_cast<std::int64_t>(budget.candidates) || guard.exceeded()) return c.fail(ErrorCode::QueryLimitExceeded);
    count.value().reset();
    std::string sql = "WITH listing AS (SELECT t.id," + query.key + " AS key FROM " + query.from + " WHERE " + query.filter + query.match +
                      ") SELECT id,key FROM listing";
    const bool descending = window.order.direction == SortDirection::Descending;
    if (window.after) {
        const auto& position = *window.after;
        // 主排序方向可变，同值始终按标识升序。空值分组必须与最终排序一致。
        const auto keyIndex = query.parameters.size() + 1;
        const auto key = "?" + std::to_string(keyIndex);
        const auto id = "?" + std::to_string(keyIndex + 1);
        std::visit([&](const auto& v) { query.parameters.emplace_back(v); }, position.key);
        query.parameters.emplace_back(position.id.toString());
        if (std::holds_alternative<std::monostate>(position.key))
            sql += " WHERE (key IS NULL AND id>" + id + ")" + (query.nullFirst ? " OR key IS NOT NULL" : "");
        else {
            sql += " WHERE (key" + std::string(descending ? "<" : ">") + key + " OR (key=" + key + " AND id>" + id + "))";
            if (query.nullable && !query.nullFirst) sql += " OR key IS NULL";
        }
    }
    sql += " ORDER BY " + (query.nullable ? "(key IS NULL) " + std::string(query.nullFirst ? "DESC" : "ASC") + "," : "") +
           "key" + (query.text ? " COLLATE BINARY" : "") + std::string(descending ? " DESC" : " ASC") + ",id ASC LIMIT " +
           std::to_string(window.size.value() + 1);
    auto q = prepare(c, sql, query.parameters);
    if (!q) return c.fail(guard.error(q.error()));
    Page<Item, ListingPosition<Id>> out;
    std::optional<ListingPosition<Id>> last;
    for (;;) {
        row = q.value()->step();
        if (!row) return c.fail(guard.error(row.error()));
        if (guard.exceeded()) return c.fail(ErrorCode::QueryLimitExceeded);
        if (!row.value()) return out;
        if (out.items.size() == static_cast<std::size_t>(window.size.value())) {
            out.next = last;
            return out;
        }
        auto id = readId<Id>(*q.value(), 0);
        auto nil = q.value()->isNull(1);
        if (!id || !nil) return c.fail(ErrorCode::IntegrityError);
        ListingKey key;
        if (!nil.value()) {
            if (query.text) {
                auto v = q.value()->text(1);
                if (!v) return c.fail(v.error());
                key = v.value();
            } else {
                auto v = q.value()->integer(1);
                if (!v) return c.fail(v.error());
                key = v.value();
            }
        }
        if (!validateListingKey(window.order.field, key)) return c.fail(ErrorCode::IntegrityError);
        auto item = find(id.value());
        if (!item) return c.fail(guard.error(item.error()));
        if (!item.value()) return c.fail(ErrorCode::IntegrityError);
        out.items.push_back(std::move(*item.value()));
        last = ListingPosition<Id>{ std::move(key), id.value() };
    }
}
/// 将领域排序字段映射为固定的节点列表达式。
std::string nodeKey(NodeSort field) {
    switch (field) {
    case NodeSort::Name:
        return "t.name";
    case NodeSort::Kind:
        return "t.kind";
    case NodeSort::Size:
        return "CASE WHEN t.kind=0 THEN NULL ELSE b.size END";
    case NodeSort::CreatedAt:
        return "t.created_at";
    case NodeSort::UpdatedAt:
        return "t.updated_at";
    }
    return {};
}
/// 为直接子项与名称搜索建立相同的活动节点范围。
Query nodeQuery(SpaceId space, NodeWindow window) {
    return { "nodes t LEFT JOIN blobs b ON b.id=t.blob_id",
             "t.space_id=?1 AND t.trashed=0 AND t.trash_entry_id IS NULL AND t.parent_id IS NOT NULL",
             { space.toString() },
             nodeKey(window.order.field),
             window.order.field == NodeSort::Name,
             window.order.field == NodeSort::Size && window.order.direction == SortDirection::Descending,
             {},
             window.order.field == NodeSort::Size };
}
}  // namespace
Result<Page<NodeDetails, ListingPosition<NodeId>>> SqliteListingReader::children(const ChildrenListing& input) {
    auto space = authorizedSpace(context_, input.actor, input.space);
    if (!space) return space.error();
    SqliteNodeRepository nodes(context_);
    auto path = nodes.findActiveDirectoryPath(input.space, input.parent);
    if (!path) return path.error();
    auto q = nodeQuery(input.space, input.window);
    q.filter += " AND t.parent_id=?2";
    q.parameters.emplace_back(input.parent.toString());
    return page<NodeDetails>(context_, q, input.window, input.budget, [&](NodeId id) { return nodes.find(id); });
}
Result<Page<NodeDetails, ListingPosition<NodeId>>> SqliteListingReader::search(const SearchListing& input) {
    auto space = authorizedSpace(context_, input.actor, input.space);
    if (!space) return space.error();
    SqliteNodeRepository nodes(context_);
    auto q = nodeQuery(input.space, input.window);
    // 匹配参数加入filter的恒真项，使候选计数也绑定全部参数。
    q.filter += " AND ?2 IS NOT NULL";
    q.parameters.emplace_back(input.text.value());
    q.match = " AND instr(t.name,?2)>0";
    return page<NodeDetails>(context_, q, input.window, input.budget, [&](NodeId id) { return nodes.find(id); });
}
Result<Page<TrashEntry, ListingPosition<TrashId>>> SqliteListingReader::trash(const TrashListing& input) {
    auto space = authorizedSpace(context_, input.actor, input.space);
    if (!space) return space.error();
    Query q{ "trash_entries t", "t.space_id=?1", { input.space.toString() }, {}, false, false, {} };
    if (space.value().kind == SpaceKind::Public && input.actor.role != UserRole::Administrator) {
        q.parameters.emplace_back(input.actor.userId.toString());
        q.filter += " AND t.sole_creator_id=?" + std::to_string(q.parameters.size());
    }
    if (input.root) {
        q.parameters.emplace_back(input.root->toString());
        q.filter += " AND t.root_node_id=?" + std::to_string(q.parameters.size());
    }
    switch (input.window.order.field) {
    case TrashSort::Name:
        q.key = "t.original_name";
        q.text = true;
        break;
    case TrashSort::Kind:
        q.key = "t.kind";
        break;
    case TrashSort::Size:
        q.key = "t.logical_bytes";
        break;
    case TrashSort::DeletedAt:
        q.key = "t.deleted_at";
        break;
    case TrashSort::ExpiresAt:
        q.key = "t.expires_at";
        break;
    }
    SqliteTrashRepository repo(context_);
    return page<TrashEntry>(context_, q, input.window, input.budget, [&](TrashId id) { return repo.find(id); });
}
Result<Page<UserProfile, ListingPosition<UserId>>> SqliteListingReader::users(const UserListing& input) {
    if (input.actor.role != UserRole::Administrator) return context_.fail(ErrorCode::Forbidden);
    Query q{ "users t", "t.lifecycle=0", {}, {}, false, false, {} };
    switch (input.window.order.field) {
    case UserSort::Login:
        q.key = "t.login";
        q.text = true;
        break;
    case UserSort::DisplayName:
        q.key = "t.display_name";
        q.text = true;
        break;
    case UserSort::Role:
        q.key = "CASE t.role WHEN 1 THEN 0 ELSE 1 END";
        break;
    case UserSort::Status:
        q.key = "1-t.enabled";
        break;
    case UserSort::CreatedAt:
        q.key = "t.created_at";
        break;
    }
    SqliteUserRepository repo(context_, limits_);
    return page<UserProfile>(context_, q, input.window, input.budget, [&](UserId id) { return repo.find(id); });
}
Result<Page<InviteInfo, ListingPosition<InviteId>>> SqliteListingReader::invites(const InviteListing& input) {
    if (input.actor.role != UserRole::Administrator) return context_.fail(ErrorCode::Forbidden);
    Query q{ "invites t", "t.hidden_at IS NULL AND ?1 IS NOT NULL", { input.asOf.time_since_epoch().count() }, {}, false, false, {} };
    switch (input.window.order.field) {
    case InviteSort::Status:
        q.key = "CASE WHEN t.revoked_at IS NOT NULL THEN 3 WHEN t.expires_at<=?1 THEN 2 WHEN t.used_count>=t.max_uses THEN 1 ELSE 0 END";
        break;
    case InviteSort::UsedCount:
        q.key = "t.used_count";
        break;
    case InviteSort::MaxUses:
        q.key = "t.max_uses";
        break;
    case InviteSort::CreatedAt:
        q.key = "t.created_at";
        break;
    case InviteSort::ExpiresAt:
        q.key = "t.expires_at";
        break;
    case InviteSort::RevokedAt:
        q.key = "t.revoked_at";
        q.nullable = true;
        break;
    }
    SqliteInviteRepository repo(context_);
    return page<InviteInfo>(context_, q, input.window, input.budget, [&](InviteId id) { return repo.find(id); });
}
Result<Page<Upload, ListingPosition<UploadId>>> SqliteListingReader::uploads(const UploadListing& input) {
    Query q{ "uploads t",
             "t.user_id=?1 AND NOT EXISTS(SELECT 1 FROM upload_history_visibility v WHERE v.upload_id=t.id)",
             { input.actor.userId.toString() },
             {},
             false,
             false,
             {} };
    switch (input.window.order.field) {
    case UploadSort::Name:
        q.key = "t.name";
        q.text = true;
        break;
    case UploadSort::Size:
        q.key = "t.length";
        break;
    case UploadSort::Status:
        q.key =
            "CASE WHEN t.state=5 THEN 1 WHEN t.state=8 OR (t.state=3 AND t.last_error IS NOT NULL) THEN 2 WHEN t.state=6 THEN 3 WHEN t.state=7 THEN 4 ELSE 0 END";
        break;
    case UploadSort::CreatedAt:
        q.key = "t.created_at";
        break;
    case UploadSort::CompletedAt:
        q.key = "CASE WHEN t.state=5 THEN t.terminal_at ELSE NULL END";
        q.nullable = true;
        break;
    }
    SqliteUploadRepository repo(context_);
    return page<Upload>(context_, q, input.window, input.budget, [&](UploadId id) { return repo.find(id); });
}
}  // namespace anof::infrastructure::sqlite
