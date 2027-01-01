#include <anof/transport/http/BrowseProtocol.h>
#include <anof/transport/http/internal/BatchHandler.h>
#include <anof/transport/http/internal/CursorJson.h>
#include <anof/transport/http/internal/FlatJson.h>
#include <anof/transport/http/internal/Sharing.h>
#include <muduox/net/http/HttpQueryParams.h>

#include <charconv>
#include <map>
#include <nlohmann/json.hpp>
#include <set>

namespace anof::http {
namespace {
using Json = nlohmann::json;
constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
/// 将任意载荷字节编码为 URL 安全的游标片段。
std::string base64(std::string_view input) {
    std::string out;
    unsigned bits = 0, count = 0;
    for (unsigned char c : input) {
        bits = (bits << 8) | c;
        count += 8;
        while (count >= 6) {
            count -= 6;
            out += alphabet[(bits >> count) & 63];
        }
    }
    if (count) out += alphabet[(bits << (6 - count)) & 63];
    return out;
}
/// 拒绝非法字符和非规范尾位，避免同一载荷出现不同拼写。
Result<std::string> unbase64(std::string_view input) {
    if (input.empty() || input.size() > kListingCursorBytes || input.size() % 4 == 1) return ErrorCode::InvalidArgument;
    std::string out;
    unsigned bits = 0, count = 0;
    for (char c : input) {
        auto v = alphabet.find(c);
        if (v == std::string_view::npos) return ErrorCode::InvalidArgument;
        bits = (bits << 6) | static_cast<unsigned>(v);
        count += 6;
        if (count >= 8) {
            count -= 8;
            out += static_cast<char>((bits >> count) & 255);
        }
    }
    if (base64(out) != input) return ErrorCode::InvalidArgument;
    return out;
}
/// 将游标字符串还原为有界整数。
Result<std::int64_t> decimal(const Json& j) {
    if (!j.is_string()) return ErrorCode::InvalidArgument;
    const auto& s = j.get_ref<const std::string&>();
    std::int64_t n = 0;
    auto r = std::from_chars(s.data(), s.data() + s.size(), n);
    if (r.ec != std::errc{} || r.ptr != s.data() + s.size() || std::to_string(n) != s)
        return ErrorCode::InvalidArgument;
    return n;
}
/// 把 JSON 字符串转换为目标类型的标识，拒绝无法原样输出的写法。
template <class Id>
Result<Id> idValue(const Json& j) {
    if (!j.is_string()) return ErrorCode::InvalidArgument;
    const auto& s = j.get_ref<const std::string&>();
    auto id = Id::parse(s);
    if (!id || id.value().toString() != s) return ErrorCode::InvalidArgument;
    return id;
}
/// 返回稳定的列表范围名，不依赖枚举数值。
const char* scopeName(ListingScope s) {
    switch (s) {
    case ListingScope::Children:
        return "children";
    case ListingScope::Search:
        return "search";
    case ListingScope::Trash:
        return "trash";
    case ListingScope::Users:
        return "users";
    case ListingScope::Invites:
        return "invites";
    case ListingScope::Uploads:
        return "uploads";
    }
    return "";
}
/// 按排序枚举序号提供静态字段名表。
template <class F>
const std::vector<std::string_view>& fields();
template <>
const std::vector<std::string_view>& fields<NodeSort>() {
    static const std::vector<std::string_view> value{ "name", "kind", "size", "created_at", "updated_at" };
    return value;
}
template <>
const std::vector<std::string_view>& fields<TrashSort>() {
    static const std::vector<std::string_view> value{ "name", "kind", "size", "deleted_at", "expires_at" };
    return value;
}
template <>
const std::vector<std::string_view>& fields<UserSort>() {
    static const std::vector<std::string_view> value{ "login", "display_name", "role", "status", "created_at" };
    return value;
}
template <>
const std::vector<std::string_view>& fields<InviteSort>() {
    static const std::vector<std::string_view> value{ "status", "used_count", "max_uses",
                                                      "created_at", "expires_at", "revoked_at" };
    return value;
}
template <>
const std::vector<std::string_view>& fields<UploadSort>() {
    static const std::vector<std::string_view> value{ "name", "size", "status", "created_at", "completed_at" };
    return value;
}
/// 将指定列表允许的字段名还原为排序枚举。
template <class F>
Result<F> fieldValue(const Json& j) {
    if (!j.is_string()) return ErrorCode::InvalidArgument;
    const auto& values = fields<F>();
    for (std::size_t i = 0; i < values.size(); ++i)
        if (j.get_ref<const std::string&>() == values[i]) return static_cast<F>(i);
    return ErrorCode::InvalidArgument;
}
/// 节点名称按字符串恢复，其余键按数值恢复。
bool stringKey(NodeSort f) { return f == NodeSort::Name; }
/// 回收站使用原名称作为文本键。
bool stringKey(TrashSort f) { return f == TrashSort::Name; }
/// 登录名和显示名都是文本位置。
bool stringKey(UserSort f) { return f == UserSort::Login || f == UserSort::DisplayName; }
/// 邀请的排序位置不使用文本键。
bool stringKey(InviteSort) { return false; }
/// 上传仅对名称使用文本位置。
bool stringKey(UploadSort f) { return f == UploadSort::Name; }
/// 限定排序类型可用的范围，目录和搜索共享节点排序。
template <class F>
bool scopeMatches(ListingScope s) {
    if constexpr (std::is_same_v<F, NodeSort>) return s == ListingScope::Children || s == ListingScope::Search;
    if constexpr (std::is_same_v<F, TrashSort>) return s == ListingScope::Trash;
    if constexpr (std::is_same_v<F, UserSort>) return s == ListingScope::Users;
    if constexpr (std::is_same_v<F, InviteSort>) return s == ListingScope::Invites;
    return s == ListingScope::Uploads;
}
/// 核对各范围必需和禁止的绑定项，不对缺项套用当前请求值。
bool validBinding(const ListingBinding& b) {
    switch (b.scope) {
    case ListingScope::Children:
        return b.space && b.parent && !b.root && !b.search && !b.inviteAsOf;
    case ListingScope::Search:
        return b.space && !b.parent && !b.root && b.search && !b.inviteAsOf;
    case ListingScope::Trash:
        return b.space && !b.parent && !b.search && !b.inviteAsOf;
    case ListingScope::Invites:
        return !b.space && !b.parent && !b.root && !b.search && b.inviteAsOf;
    case ListingScope::Users:
    case ListingScope::Uploads:
        return !b.space && !b.parent && !b.root && !b.search && !b.inviteAsOf;
    }
    return false;
}
/// 保存解码后的独立参数，便于识别重复键。
using Query = std::map<std::string, std::string>;
/// 按百分号编码解析列表查询，只允许通用分页参数和本操作列出的额外键。
Result<Query> queryValues(std::string_view input, std::initializer_list<std::string_view> extra) {
    auto parsed = muduox::net::parseHttpQuery(input, muduox::net::HttpQueryMode::Percent, { 8192, 8, 4096 });
    auto* params = std::get_if<muduox::net::HttpQueryParams>(&parsed);
    if (!params) return ErrorCode::InvalidArgument;
    Query q;
    for (const auto& p : *params) {
        bool allowed = p.name == "sort_by" || p.name == "sort_order" || p.name == "limit" || p.name == "cursor";
        for (auto e : extra) allowed = allowed || p.name == e;
        if (!allowed || !p.hasEquals || p.value.empty() || !q.emplace(p.name, p.value).second)
            return ErrorCode::InvalidArgument;
    }
    return q;
}
/// 组合页大小与排序约束，续页还须符合原位置的范围。
template <class F, class Id>
Result<BrowsePageCommand<F, Id>> pageQuery(const Query& q, ListingOrder<F> order, ListingScope scope,
                                           const CursorAuthenticator& auth) {
    BrowsePageCommand<F, Id> out{ order, PageSize::from(100).value(), {} };
    if (auto it = q.find("sort_by"); it != q.end()) {
        auto f = fieldValue<F>(it->second);
        if (!f) return f.error();
        out.order.field = f.value();
    }
    if (auto it = q.find("sort_order"); it != q.end()) {
        if (it->second != "asc" && it->second != "desc") return ErrorCode::InvalidArgument;
        out.order.direction = it->second == "asc" ? SortDirection::Ascending : SortDirection::Descending;
    }
    if (auto it = q.find("limit"); it != q.end()) {
        auto n = decimal(it->second);
        if (!n) return n.error();
        auto size = PageSize::from(n.value());
        if (!size) return size.error();
        out.size = size.value();
    }
    if (auto it = q.find("cursor"); it != q.end()) {
        auto c = decodeListingCursor<F, Id>(it->second, auth);
        if (!c) return c.error();
        if (c.value().binding.scope != scope || c.value().size != out.size ||
            c.value().order.field != out.order.field || c.value().order.direction != out.order.direction)
            return ErrorCode::InvalidArgument;
        out.after = std::move(c).value();
    }
    return out;
}
}  // namespace
namespace internal {
/// 对序列化载荷签名，载荷和最终游标分别受限。
Result<std::string> signCursor(const Json& j, const CursorAuthenticator& auth) {
    auto payload = j.dump();
    if (payload.size() > kListingCursorPayloadBytes) return ErrorCode::InternalError;
    auto tag = auth.sign(payload);
    if (!tag) return ErrorCode::InternalError;
    auto out = base64(payload) + "." +
               base64(std::string_view(reinterpret_cast<const char*>(tag.value().data()), tag.value().size()));
    if (out.size() > kListingCursorBytes) return ErrorCode::InternalError;
    return out;
}
/// 先认证原始字节再解析对象，签名器失败与无效游标分开报告。
Result<Json> readCursor(std::string_view input, const CursorAuthenticator& auth, const std::set<std::string>& names, int version) {
    if (input.size() > kListingCursorBytes) return ErrorCode::InvalidArgument;
    const auto dot = input.find('.');
    if (dot == std::string_view::npos) return ErrorCode::InvalidArgument;
    auto payload = unbase64(input.substr(0, dot)), tag = unbase64(input.substr(dot + 1));
    if (!payload || !tag || payload.value().size() > kListingCursorPayloadBytes || tag.value().size() != 32)
        return ErrorCode::InvalidArgument;
    CursorTag bytes{};
    std::copy(tag.value().begin(), tag.value().end(), bytes.begin());
    // 验证的是收到的字节，不能先解析再按新的字段顺序验签。
    auto verified = auth.verify(payload.value(), bytes);
    if (!verified) return ErrorCode::InternalError;
    if (!verified.value()) return ErrorCode::InvalidArgument;
    std::set<std::string> seen;
    bool valid = true;
    Json j;
    try {
        j = Json::parse(payload.value(), [&](int depth, Json::parse_event_t event, Json& v) {
            if (event == Json::parse_event_t::key) {
                const auto key = v.get<std::string>();
                if (!names.count(key) || !seen.insert(key).second) valid = false;
            }
            if (event == Json::parse_event_t::array_start || (event == Json::parse_event_t::object_start && depth != 0))
                valid = false;
            return true;
        });
    } catch (const Json::exception&) {
        return ErrorCode::InvalidArgument;
    }
    if (!valid || !j.is_object() || seen != names || !j["v"].is_number_integer() || j["v"] != version ||
        !j["limit"].is_number_integer())
        return ErrorCode::InvalidArgument;
    return j;
}
}  // namespace internal
using internal::readCursor;
using internal::signCursor;

template <class F, class Id>
Result<BoundListingCursor<F, Id>> decodeListingCursor(std::string_view input, const CursorAuthenticator& auth) {
    static const std::set<std::string> names{ "v", "scope", "instance_id", "user_id", "space_id",
                                              "parent_id", "root_node_id", "q", "sort_by", "sort_order",
                                              "limit", "as_of", "key", "id" };
    auto parsed = readCursor(input, auth, names);
    if (!parsed) return parsed.error();
    auto& j = parsed.value();
    auto instance = idValue<InstanceId>(j["instance_id"]);
    auto user = idValue<UserId>(j["user_id"]);
    auto id = idValue<Id>(j["id"]);
    auto field = fieldValue<F>(j["sort_by"]);
    if (!instance || !user || !id || !field || (j["sort_order"] != "asc" && j["sort_order"] != "desc") ||
        j["limit"] < 1 || j["limit"] > 200)
        return ErrorCode::InvalidArgument;
    std::optional<ListingScope> scope;
    for (auto s : { ListingScope::Children, ListingScope::Search, ListingScope::Trash, ListingScope::Users,
                    ListingScope::Invites, ListingScope::Uploads })
        if (j["scope"] == scopeName(s)) scope = s;
    if (!scope || !scopeMatches<F>(*scope)) return ErrorCode::InvalidArgument;
    ListingBinding binding{ instance.value(), user.value(), *scope, {}, {}, {}, {}, {} };
    if (!j["space_id"].is_null()) {
        auto v = idValue<SpaceId>(j["space_id"]);
        if (!v) return v.error();
        binding.space = v.value();
    }
    if (!j["parent_id"].is_null()) {
        auto v = idValue<NodeId>(j["parent_id"]);
        if (!v) return v.error();
        binding.parent = v.value();
    }
    if (!j["root_node_id"].is_null()) {
        auto v = idValue<NodeId>(j["root_node_id"]);
        if (!v) return v.error();
        binding.root = v.value();
    }
    if (!j["q"].is_null()) {
        if (!j["q"].is_string()) return ErrorCode::InvalidArgument;
        auto v = SearchText::parse(j["q"].get<std::string>());
        if (!v) return v.error();
        binding.search = v.value();
    }
    if (!j["as_of"].is_null()) {
        auto v = decimal(j["as_of"]);
        if (!v) return v.error();
        binding.inviteAsOf = UtcTime(std::chrono::microseconds(v.value()));
    }
    // 后续读取搜索文本等可选字段前，先保证其存在性符合范围。
    if (!validBinding(binding)) return ErrorCode::InvalidArgument;
    ListingKey key;
    if (!j["key"].is_null()) {
        if (stringKey(field.value())) {
            if (!j["key"].is_string()) return ErrorCode::InvalidArgument;
            key = j["key"].get<std::string>();
        } else {
            auto v = decimal(j["key"]);
            if (!v) return v.error();
            key = v.value();
        }
    }
    // 键的可空性和取值范围取决于排序字段，仅检查 JSON 类型还不够。
    if (!validateListingKey(field.value(), key)) return ErrorCode::InvalidArgument;
    return BoundListingCursor<F, Id>{ std::move(binding),
                                      { field.value(), j["sort_order"] == "asc" ? SortDirection::Ascending
                                                                                : SortDirection::Descending },
                                      PageSize::from(j["limit"].get<int>()).value(),
                                      { std::move(key), id.value() } };
}
template <class F, class Id>
Result<std::string> encodeListingCursor(const BoundListingCursor<F, Id>& c, const CursorAuthenticator& auth) {
    if (!validBinding(c.binding) || !scopeMatches<F>(c.binding.scope) ||
        !validateListingWindow(ListingWindow<F, Id>{ c.order, c.size, c.position }))
        return ErrorCode::InternalError;
    const auto& b = c.binding;
    Json key = nullptr;
    if (auto s = std::get_if<std::string>(&c.position.key)) key = *s;
    if (auto n = std::get_if<std::int64_t>(&c.position.key)) key = std::to_string(*n);
    Json j{ { "v", 2 },
            { "scope", scopeName(b.scope) },
            { "instance_id", b.instance.toString() },
            { "user_id", b.user.toString() },
            { "space_id", b.space ? Json(b.space->toString()) : Json(nullptr) },
            { "parent_id", b.parent ? Json(b.parent->toString()) : Json(nullptr) },
            { "root_node_id", b.root ? Json(b.root->toString()) : Json(nullptr) },
            { "q", b.search ? Json(b.search->value()) : Json(nullptr) },
            { "sort_by", fields<F>()[static_cast<std::size_t>(c.order.field)] },
            { "sort_order", c.order.direction == SortDirection::Ascending ? "asc" : "desc" },
            { "limit", c.size.value() },
            { "as_of", b.inviteAsOf ? Json(std::to_string(b.inviteAsOf->time_since_epoch().count())) : Json(nullptr) },
            { "key", key },
            { "id", c.position.id.toString() } };
    return signCursor(j, auth);
}
namespace {
/// 将注销任务状态映射为游标可携带的稳定名称。
const char* stateName(DeletionState state) {
    switch (state) {
    case DeletionState::Processing:
        return "PROCESSING";
    case DeletionState::Blocked:
        return "BLOCKED";
    case DeletionState::Completed:
        return "COMPLETED";
    }
    throw std::logic_error("Invalid deletion state");
}
/// 按允许的状态名解码注销任务筛选。
Result<DeletionState> readState(const Json& value) {
    for (auto state : { DeletionState::Processing, DeletionState::Blocked, DeletionState::Completed })
        if (value == stateName(state)) return state;
    return ErrorCode::InvalidArgument;
}
}  // namespace
Result<std::string> internal::encodeDeletionCursor(const DeletionListCursor& c, const CursorAuthenticator& auth) {
    return signCursor({ { "v", 2 },
                        { "scope", "user_deletions" },
                        { "instance_id", c.instance.toString() },
                        { "user_id", c.actor.toString() },
                        { "state", c.state ? Json(stateName(*c.state)) : Json(nullptr) },
                        { "limit", c.size.value() },
                        { "accepted_at", std::to_string(c.position.acceptedAt.time_since_epoch().count()) },
                        { "id", c.position.userId.toString() } },
                      auth);
}
Result<ListDeletions> internal::parseDeletionList(std::string_view input, const CursorAuthenticator& auth) {
    auto query = queryValues(input, { "state" });
    if (!query) return query.error();
    const auto& q = query.value();
    if (q.count("sort_by") || q.count("sort_order")) return ErrorCode::InvalidArgument;
    ListDeletions command{ {}, PageSize::from(100).value(), {} };
    if (q.count("limit")) {
        auto n = decimal(q.at("limit"));
        if (!n) return n.error();
        auto size = PageSize::from(n.value());
        if (!size) return size.error();
        command.size = size.value();
    }
    if (q.count("state")) {
        auto state = readState(q.at("state"));
        if (!state) return state.error();
        command.state = state.value();
    }
    if (!q.count("cursor")) return command;
    static const std::set<std::string> names{ "v", "scope", "instance_id", "user_id",
                                              "state", "limit", "accepted_at", "id" };
    auto parsed = readCursor(q.at("cursor"), auth, names);
    if (!parsed) return parsed.error();
    const auto& j = parsed.value();
    auto instance = idValue<InstanceId>(j.at("instance_id"));
    auto actor = idValue<UserId>(j.at("user_id"));
    auto id = idValue<UserId>(j.at("id"));
    auto time = decimal(j.at("accepted_at"));
    if (j.at("scope") != "user_deletions" || !instance || !actor || !id || !time || j.at("limit") < 1 ||
        j.at("limit") > 200)
        return ErrorCode::InvalidArgument;
    std::optional<DeletionState> state;
    if (!j.at("state").is_null()) {
        auto value = readState(j.at("state"));
        if (!value) return value.error();
        state = value.value();
    }
    command.after = DeletionListCursor{ instance.value(),
                                        actor.value(),
                                        state,
                                        PageSize::from(j.at("limit").get<int>()).value(),
                                        { UtcTime(std::chrono::microseconds(time.value())), id.value() } };
    return command;
}
Result<BrowseChildrenCommand> parseBrowseChildren(std::string_view parent, std::string_view input,
                                                  const CursorAuthenticator& a) {
    auto id = idValue<NodeId>(std::string(parent));
    auto q = queryValues(input, {});
    if (!id || !q) return ErrorCode::InvalidArgument;
    auto page = pageQuery<NodeSort, NodeId>(q.value(), kNodeOrder, ListingScope::Children, a);
    if (!page) return page.error();
    if (page.value().after && page.value().after->binding.parent != id.value()) return ErrorCode::InvalidArgument;
    return BrowseChildrenCommand{ page.value(), id.value() };
}
Result<BrowseSearchCommand> parseBrowseSearch(std::string_view input, const CursorAuthenticator& a) {
    auto q = queryValues(input, { "space_id", "q" });
    if (!q) return q.error();
    auto space = idValue<SpaceId>(q.value()["space_id"]);
    auto text = SearchText::parse(q.value()["q"]);
    if (!space || !text) return ErrorCode::InvalidArgument;
    auto page = pageQuery<NodeSort, NodeId>(q.value(), kNodeOrder, ListingScope::Search, a);
    if (!page) return page.error();
    if (page.value().after && (page.value().after->binding.space != space.value() ||
                               page.value().after->binding.search->value() != text.value().value()))
        return ErrorCode::InvalidArgument;
    return BrowseSearchCommand{ page.value(), space.value(), text.value() };
}
Result<BrowseTrashCommand> parseBrowseTrash(std::string_view input, const CursorAuthenticator& a) {
    auto q = queryValues(input, { "space_id", "root_node_id" });
    if (!q) return q.error();
    auto space = idValue<SpaceId>(q.value()["space_id"]);
    if (!space) return space.error();
    std::optional<NodeId> root;
    if (q.value().count("root_node_id")) {
        auto v = idValue<NodeId>(q.value()["root_node_id"]);
        if (!v) return v.error();
        root = v.value();
    }
    auto page = pageQuery<TrashSort, TrashId>(q.value(), kTrashOrder, ListingScope::Trash, a);
    if (!page) return page.error();
    if (page.value().after &&
        (page.value().after->binding.space != space.value() || page.value().after->binding.root != root))
        return ErrorCode::InvalidArgument;
    return BrowseTrashCommand{ page.value(), space.value(), root };
}
Result<BrowseUsersCommand> parseBrowseUsers(std::string_view input, const CursorAuthenticator& a) {
    auto q = queryValues(input, {});
    if (!q) return q.error();
    return pageQuery<UserSort, UserId>(q.value(), kUserOrder, ListingScope::Users, a);
}
Result<BrowseInvitesCommand> parseBrowseInvites(std::string_view input, const CursorAuthenticator& a) {
    auto q = queryValues(input, {});
    if (!q) return q.error();
    return pageQuery<InviteSort, InviteId>(q.value(), kInviteOrder, ListingScope::Invites, a);
}
Result<UploadHistoryQuery> parseBrowseUploads(std::string_view input, const CursorAuthenticator& a) {
    auto q = queryValues(input, { "client_upload_id" });
    if (!q) return q.error();
    auto page = pageQuery<UploadSort, UploadId>(q.value(), kUploadOrder, ListingScope::Uploads, a);
    if (!page) return page.error();
    if (q.value().count("client_upload_id")) {
        // 创建键定位已有任务，不沿用普通历史列表的排序位置。
        if (q.value().count("cursor") || q.value().count("sort_by") || q.value().count("sort_order"))
            return ErrorCode::InvalidArgument;
        auto id = idValue<OperationId>(q.value()["client_upload_id"]);
        if (!id) return id.error();
        return UploadHistoryQuery{ FindUploadHistoryCommand{ id.value() } };
    }
    return UploadHistoryQuery{ page.value() };
}
Parsed<RestoreOriginalPathCommand> parseRestoreOriginalPath(std::string_view body, TrashId id,
                                                            DriveCondition condition) {
    internal::FlatJson j{};
    if (auto e = j.parse(body)) return *e;
    return RestoreOriginalPathCommand{ id, condition };
}
template Result<std::string> encodeListingCursor(const BoundListingCursor<NodeSort, NodeId>&,
                                                 const CursorAuthenticator&);
template Result<BoundListingCursor<NodeSort, NodeId>> decodeListingCursor(std::string_view, const CursorAuthenticator&);
template Result<std::string> encodeListingCursor(const BoundListingCursor<TrashSort, TrashId>&,
                                                 const CursorAuthenticator&);
template Result<BoundListingCursor<TrashSort, TrashId>> decodeListingCursor(std::string_view,
                                                                            const CursorAuthenticator&);
template Result<std::string> encodeListingCursor(const BoundListingCursor<UserSort, UserId>&,
                                                 const CursorAuthenticator&);
template Result<BoundListingCursor<UserSort, UserId>> decodeListingCursor(std::string_view, const CursorAuthenticator&);
template Result<std::string> encodeListingCursor(const BoundListingCursor<InviteSort, InviteId>&,
                                                 const CursorAuthenticator&);
template Result<BoundListingCursor<InviteSort, InviteId>> decodeListingCursor(std::string_view,
                                                                              const CursorAuthenticator&);
template Result<std::string> encodeListingCursor(const BoundListingCursor<UploadSort, UploadId>&,
                                                 const CursorAuthenticator&);
template Result<BoundListingCursor<UploadSort, UploadId>> decodeListingCursor(std::string_view,
                                                                              const CursorAuthenticator&);
namespace internal {
namespace {
/// 首次查询默认取 100 项，续页未重发 limit 时继承签名值。
Result<PageSize> shareLimit(const Query& q, const Json* cursor = nullptr) {
    if (q.count("sort_by") || q.count("sort_order")) return ErrorCode::InvalidArgument;
    if (cursor && (cursor->at("limit") < 1 || cursor->at("limit") > 200)) return ErrorCode::InvalidArgument;
    auto limit = cursor ? cursor->at("limit").get<int>() : 100;
    if (!q.count("limit")) return PageSize::from(limit);
    auto n = decimal(q.at("limit"));
    if (!n || (cursor && n.value() != limit)) return ErrorCode::InvalidArgument;
    return PageSize::from(n.value());
}
}  // namespace
Result<std::string> shareCursor(UserId owner, PageSize limit, const SharePosition& p, const CursorAuthenticator& auth) {
    return signCursor({ { "v", 2 },
                        { "scope", "shares" },
                        { "owner", owner.toString() },
                        { "limit", limit.value() },
                        { "created", std::to_string(p.createdAt.time_since_epoch().count()) },
                        { "id", p.id.toString() } },
                      auth);
}
Result<ListShares> shareQuery(std::string_view input, const CursorAuthenticator& auth) {
    auto query = queryValues(input, { "client_share_id" });
    if (!query) return query.error();
    const auto& q = query.value();
    auto size = shareLimit(q);
    if (!size) return size.error();
    ListShares cmd{ {}, size.value(), {}, {} };
    if (q.count("client_share_id")) {
        auto key = idValue<OperationId>(q.at("client_share_id"));
        if (!key || q.size() != 1) return ErrorCode::InvalidArgument;
        cmd.clientShareId = key.value();
    }
    if (!q.count("cursor")) return cmd;
    auto parsed = readCursor(q.at("cursor"), auth, { "v", "scope", "owner", "limit", "created", "id" });
    if (!parsed) return parsed.error();
    const auto& j = parsed.value();
    auto owner = idValue<UserId>(j.at("owner"));
    auto key = idValue<ShareId>(j.at("id"));
    auto at = decimal(j.at("created"));
    auto limit = shareLimit(q, &j);
    if (j.at("scope") != "shares" || !owner || !key || !at || !limit) return ErrorCode::InvalidArgument;
    cmd.limit = limit.value();
    cmd.cursorOwner = owner.value();
    cmd.after = SharePosition{ UtcTime{ std::chrono::microseconds{ at.value() } }, key.value() };
    return cmd;
}
Result<std::string> childCursor(ShareId share, NodeId parent, PageSize limit, const ChildPosition& p,
                                const CursorAuthenticator& auth) {
    return signCursor({ { "v", 2 },
                        { "scope", "shared_children" },
                        { "share", share.toString() },
                        { "parent", parent.toString() },
                        { "limit", limit.value() },
                        { "name", p.name },
                        { "id", p.id.toString() } },
                      auth);
}
Result<ListSharedChildren> childQuery(std::string_view input, ShareAccess access, NodeId parent,
                                      const CursorAuthenticator& auth) {
    auto query = queryValues(input, {});
    if (!query) return query.error();
    const auto& q = query.value();
    auto size = shareLimit(q);
    if (!size) return size.error();
    ListSharedChildren cmd{ std::move(access), parent, size.value(), {} };
    if (!q.count("cursor")) return cmd;
    auto parsed = readCursor(q.at("cursor"), auth, { "v", "scope", "share", "parent", "limit", "name", "id" });
    if (!parsed) return parsed.error();
    const auto& j = parsed.value();
    auto key = idValue<NodeId>(j.at("id"));
    auto limit = shareLimit(q, &j);
    if (!key || !limit || j.at("scope") != "shared_children" || j.at("share") != cmd.access.id.toString() ||
        j.at("parent") != parent.toString() || !j.at("name").is_string())
        return ErrorCode::InvalidArgument;
    cmd.limit = limit.value();
    cmd.after = ChildPosition{ j.at("name").get<std::string>(), key.value() };
    return cmd;
}
}  // namespace internal
}  // namespace anof::http
