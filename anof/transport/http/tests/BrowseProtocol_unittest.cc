// 覆盖六类列表的查询约束、游标认证及历史表示。

#define BOOST_TEST_MODULE BrowseProtocol
#include <anof/transport/http/BrowseResponse.h>
#include <anof/transport/http/DriveRequest.h>

#include <nlohmann/json.hpp>

#include "DriveTestSupport.h"
using namespace anof;
using namespace anof::http;
using namespace anof::http::testing;
namespace {
using Json = nlohmann::json;
/// 独立的三字节分组编码，作为生产流式位编码的wire对照。
/// 独立编码测试载荷，避免依赖被测游标生成逻辑。
std::string base64(std::string_view bytes) {
    constexpr char chars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    for (std::size_t i = 0; i < bytes.size(); i += 3) {
        unsigned word = static_cast<unsigned char>(bytes[i]) << 16;
        if (i + 1 < bytes.size()) word |= static_cast<unsigned char>(bytes[i + 1]) << 8;
        if (i + 2 < bytes.size()) word |= static_cast<unsigned char>(bytes[i + 2]);
        out += chars[(word >> 18) & 63];
        out += chars[(word >> 12) & 63];
        if (i + 1 < bytes.size()) out += chars[(word >> 6) & 63];
        if (i + 2 < bytes.size()) out += chars[word & 63];
    }
    return out;
}
/// 对手工构造的字节签名，使异常输入能进入认证之后的结构检查。
std::string signedPayload(std::string text, CursorFixture& a) {
    auto tag = a.sign(text).value();
    return base64(text) + "." + base64({ reinterpret_cast<const char*>(tag.data()), tag.size() });
}
auto cursor() {
    return listingCursor(driveUser, ListingScope::Children, kNodeOrder, std::string("家庭"), driveNode, uploadSpace,
                         uploadParent);
}
Json payload() {
    return { { "v", 2 },
             { "scope", "children" },
             { "instance_id", browseInstance.toString() },
             { "user_id", driveUser.toString() },
             { "space_id", uploadSpace.toString() },
             { "parent_id", uploadParent.toString() },
             { "root_node_id", nullptr },
             { "q", nullptr },
             { "sort_by", "name" },
             { "sort_order", "asc" },
             { "limit", 100 },
             { "as_of", nullptr },
             { "key", "家庭" },
             { "id", driveNode.toString() } };
}
bool decodes(std::string_view wire, const CursorAuthenticator& a) { return bool(decodeListingCursor<NodeSort, NodeId>(wire, a)); }
const auto rid = RequestId::parse("90000000-0000-4000-8000-000000000001").value();
}  // namespace
// 对照每类列表的默认顺序，逐个尝试所有允许的字段和方向。
BOOST_AUTO_TEST_CASE(allSixDefaultsAllSortFieldsAndBothDirections) {
    CursorFixture a;
    auto children = parseBrowseChildren(uploadParent.toString(), "", a);
    BOOST_REQUIRE(children);
    BOOST_CHECK(children.value().order.field == NodeSort::Name);
    BOOST_CHECK(children.value().order.direction == SortDirection::Ascending);
    BOOST_CHECK_EQUAL(children.value().size.value(), 100);
    const auto search = "space_id=" + uploadSpace.toString() + "&q=x";
    const auto trash = "space_id=" + uploadSpace.toString();
    BOOST_CHECK(parseBrowseSearch(search, a).value().order.direction == SortDirection::Ascending);
    BOOST_CHECK(parseBrowseTrash(trash, a).value().order.direction == SortDirection::Descending);
    BOOST_CHECK(parseBrowseUsers("", a).value().order.direction == SortDirection::Ascending);
    BOOST_CHECK(parseBrowseInvites("", a).value().order.direction == SortDirection::Descending);
    BOOST_CHECK(std::get<BrowseUploadsCommand>(parseBrowseUploads("", a).value()).order.direction == SortDirection::Descending);
    for (auto direction : { "asc", "desc" }) {
        for (auto field : { "name", "kind", "size", "created_at", "updated_at" }) {
            auto q = std::string("sort_by=") + field + "&sort_order=" + direction + "&limit=200";
            BOOST_CHECK(parseBrowseChildren(uploadParent.toString(), q, a));
            BOOST_CHECK(parseBrowseSearch(search + "&" + q, a));
        }
        for (auto field : { "name", "kind", "size", "deleted_at", "expires_at" })
            BOOST_CHECK(parseBrowseTrash(trash + "&sort_by=" + field + "&sort_order=" + direction, a));
        for (auto field : { "login", "display_name", "role", "status", "created_at" })
            BOOST_CHECK(parseBrowseUsers(std::string("sort_by=") + field + "&sort_order=" + direction, a));
        for (auto field : { "status", "used_count", "max_uses", "created_at", "expires_at", "revoked_at" })
            BOOST_CHECK(parseBrowseInvites(std::string("sort_by=") + field + "&sort_order=" + direction, a));
        for (auto field : { "name", "size", "status", "created_at", "completed_at" })
            BOOST_CHECK(parseBrowseUploads(std::string("sort_by=") + field + "&sort_order=" + direction, a));
    }
    BOOST_CHECK(parseBrowseUsers("sort_order=desc", a).value().order.field == UserSort::Login);
    BOOST_CHECK(parseBrowseInvites("sort_by=status", a).value().order.direction == SortDirection::Descending);
}
// 解码后重名、未知参数和页大小越界均不能进入分页命令。
BOOST_AUTO_TEST_CASE(queryAllowlistsDuplicateDecodedNamesAndRanges) {
    CursorFixture a;
    const auto scope = "space_id=" + uploadSpace.toString();
    for (auto q : { "limit=0", "limit=201", "limit=01", "limit=+1", "limit=-1", "limit=1e2", "limit=1&%6cimit=2",
                    "limit=", "cursor=", "cursor=bad", "sort_by=path", "sort_order=ASC", "sort_by=name&sort_by=size",
                    "q=foo", "offset=0", "cursor=%zz" }) {
        BOOST_CHECK(!parseBrowseChildren(uploadParent.toString(), q, a));
        BOOST_CHECK(!parseBrowseUsers(q, a));
        BOOST_CHECK(!parseBrowseInvites(q, a));
        BOOST_CHECK(!parseBrowseUploads(q, a));
    }
    BOOST_CHECK(!parseBrowseSearch(scope + "&q=x&q=y", a));
    BOOST_CHECK(!parseBrowseSearch(scope + "&q=x&root_node_id=" + driveNode.toString(), a));
    BOOST_CHECK(!parseBrowseTrash(scope + "&q=x", a));
    BOOST_CHECK(!parseBrowseTrash(scope + "&space_id=" + uploadSpace.toString(), a));
    BOOST_CHECK(!parseBrowseSearch(scope, a));
    BOOST_CHECK(!parseBrowseTrash("", a));
}
// 已签名位置应完整往返，篡改或更换签名器后不能继续使用。
BOOST_AUTO_TEST_CASE(signedCursorPreservesAllBindingsAndRejectsMutationRotation) {
    CursorFixture a;
    auto c = cursor();
    auto wire = encodeListingCursor(c, a);
    BOOST_REQUIRE(wire);
    BOOST_CHECK_EQUAL(wire.value(), signedPayload(payload().dump(), a));
    auto d = decodeListingCursor<NodeSort, NodeId>(wire.value(), a);
    BOOST_REQUIRE(d);
    BOOST_CHECK(d.value().binding.instance == browseInstance);
    BOOST_CHECK(d.value().binding.user == driveUser);
    BOOST_CHECK(d.value().binding.space == uploadSpace);
    BOOST_CHECK(d.value().binding.parent == uploadParent);
    BOOST_CHECK_EQUAL(std::get<std::string>(d.value().position.key), "家庭");
    BOOST_CHECK(parseBrowseChildren(uploadParent.toString(), "cursor=" + wire.value(), a));
    BOOST_CHECK(!parseBrowseChildren(uploadParent.toString(), "limit=1&cursor=" + wire.value(), a));
    BOOST_CHECK(!parseBrowseChildren(driveNode.toString(), "cursor=" + wire.value(), a));
    BOOST_CHECK(!parseBrowseChildren(uploadParent.toString(), "sort_order=desc&cursor=" + wire.value(), a));
    auto tampered = wire.value();
    tampered[5] = tampered[5] == 'A' ? 'B' : 'A';
    BOOST_CHECK(!decodes(tampered, a));
    tampered = wire.value();
    tampered.back() = tampered.back() == 'A' ? 'Q' : 'A';
    BOOST_CHECK(!decodes(tampered, a));
    CursorFixture other;
    BOOST_CHECK(!decodes(wire.value(), other));
    for (auto bad : { wire.value() + "=", wire.value() + ".x", std::string("a.a"), std::string(2049, 'a'),
                      std::string("AA+.AA/") })
        BOOST_CHECK(!decodes(bad, a));
    auto tagBits = wire.value();
    tagBits.back() = 'B';
    BOOST_CHECK(!decodes(tagBits, a));
    a.error = ErrorCode::InternalError;
    auto failure = decodeListingCursor<NodeSort, NodeId>(wire.value(), a);
    BOOST_REQUIRE(!failure);
    BOOST_CHECK(failure.error().code == ErrorCode::InternalError);
}
// 用有效签名包裹畸形对象，确认认证成功也不能绕过字段检查。
BOOST_AUTO_TEST_CASE(strictSignedPayloadUnknownDuplicateFieldsTypesAndNulls) {
    CursorFixture a;
    auto valid = payload();
    BOOST_CHECK(decodes(signedPayload(valid.dump(), a), a));
    for (const auto& name : { "v", "scope", "instance_id", "user_id", "space_id", "parent_id", "root_node_id", "q",
                              "sort_by", "sort_order", "limit", "as_of", "key", "id" }) {
        auto j = valid;
        j.erase(name);
        BOOST_CHECK(!decodes(signedPayload(j.dump(), a), a));
        auto text = valid.dump();
        text.pop_back();
        text += ",\"" + std::string(name) + "\":" + valid[name].dump() + "}";
        BOOST_CHECK(!decodes(signedPayload(text, a), a));
    }
    for (auto change : std::vector<std::pair<std::string, Json>>{ { "v", 1 },
                                                                  { "v", 2.0 },
                                                                  { "limit", "100" },
                                                                  { "limit", 201 },
                                                                  { "space_id", nullptr },
                                                                  { "parent_id", nullptr },
                                                                  { "q", "x" },
                                                                  { "as_of", "0" },
                                                                  { "key", 0 },
                                                                  { "id", "bad" },
                                                                  { "root_node_id", driveNode.toString() },
                                                                  { "sort_order", "ASC" },
                                                                  { "scope", "users" },
                                                                  { "key", Json::array() } }) {
        auto j = valid;
        j[change.first] = change.second;
        BOOST_CHECK(!decodes(signedPayload(j.dump(), a), a));
    }
    auto j = valid;
    j["extra"] = 1;
    BOOST_CHECK(!decodes(signedPayload(j.dump(), a), a));
    auto duplicate = valid.dump();
    duplicate.pop_back();
    duplicate += ",\"\\u0076\":2}";
    BOOST_CHECK(!decodes(signedPayload(duplicate, a), a));
    BOOST_CHECK(!decodes(signedPayload(valid.dump() + "{}", a), a));
    BOOST_CHECK(!decodes(signedPayload("{\"key\":\"\xc0\xaf\"}", a), a));
}
// 区分空排序键和数值零，验证十进制格式及载荷字节上限。
BOOST_AUTO_TEST_CASE(decimalNullRulesAndCursorPayloadByteBounds) {
    CursorFixture a;
    auto j = payload();
    j["sort_by"] = "size";
    for (auto key : std::vector<Json>{ nullptr, "0", "9223372036854775807" }) {
        j["key"] = key;
        BOOST_CHECK(decodes(signedPayload(j.dump(), a), a));
    }
    for (auto key : std::vector<Json>{ 0, "00", "-0", "+1", "1.0", "1e2", "9223372036854775808", "-1" }) {
        j["key"] = key;
        BOOST_CHECK(!decodes(signedPayload(j.dump(), a), a));
    }
    j["sort_by"] = "created_at";
    for (const auto& date :
         { "0000-01-01T00:00:00.000000Z", "1900-02-29T00:00:00.000000Z", "2026-02-30T00:00:00.000000Z",
           "2026-13-01T00:00:00.000000Z", "2026-01-00T00:00:00.000000Z", "2026-01-01T24:00:00.000000Z",
           "2026-01-01T00:60:00.000000Z", "2026-01-01T00:00:60.000000Z", "2026-01-01T00:00:00Z",
           "2026-01-01T00:00:00.00000Z", "2026-01-01T00:00:00.0000000Z", "2026-01-01T00:00:00.000000+00:00",
           "2026-01-01t00:00:00.000000Z", "2026-01-01T00:00:00.00000xZ" }) {
        j["key"] = date;
        BOOST_CHECK(!decodes(signedPayload(j.dump(), a), a));
    }
    j["key"] = "-9223372036854775808";
    BOOST_CHECK(decodes(signedPayload(j.dump(), a), a));
    j["key"] = nullptr;
    BOOST_CHECK(!decodes(signedPayload(j.dump(), a), a));
    auto text = payload().dump();
    text.resize(kListingCursorPayloadBytes, ' ');
    auto wire = signedPayload(text, a);
    BOOST_CHECK_LE(wire.size(), kListingCursorBytes);
    BOOST_CHECK(decodes(wire, a));
    text += ' ';
    BOOST_CHECK(!decodes(signedPayload(text, a), a));
    auto encoded = encodeListingCursor(cursor(), a);
    BOOST_REQUIRE(encoded);
    bool rawUtf8 = false;
    for (const auto& entry : a.tags)
        if (entry.first.find("家庭") != std::string::npos) rawUtf8 = true;
    BOOST_CHECK(rawUtf8);
}
// 应用提前截页时仍应保留邀请基准时间与真实末项。
BOOST_AUTO_TEST_CASE(inviteAsOfAndApplicationShortenedPages) {
    CursorFixture a;
    const auto invite = InviteId::parse(driveNode.toString()).value();
    const UtcTime asOf(std::chrono::microseconds(-1));
    InviteInfo info{ invite,
                     driveUser,
                     UtcTime{},
                     UtcTime(std::chrono::hours(1)),
                     InviteUseLimit::from(1).value(),
                     InviteUseCount::from(0).value(),
                     {} };
    auto next = listingCursor(driveUser, ListingScope::Invites, kInviteOrder, std::int64_t{ 0 }, invite, {}, {}, {}, {}, asOf);
    InviteListingPage p{ asOf, { { info }, next } };
    auto r = browseInvitesResponse(p, rid, a);
    BOOST_REQUIRE(r);
    auto j = Json::parse(r.value().body);
    BOOST_CHECK_EQUAL(j["as_of"], "1969-12-31T23:59:59.999999Z");
    auto query = parseBrowseInvites("cursor=" + j["next_cursor"].get<std::string>(), a);
    BOOST_REQUIRE(query);
    BOOST_CHECK(query.value().after->binding.inviteAsOf == asOf);
    BOOST_CHECK_EQUAL(query.value().size.value(), 100);
    p.page.next->binding.inviteAsOf = UtcTime{};
    BOOST_CHECK(!browseInvitesResponse(p, rid, a));
}
// 普通列表隐藏的任务按键仍可核对，原始目标不随改投改变。
BOOST_AUTO_TEST_CASE(historyDtosRetainOriginalTargetAndHiddenLookup) {
    CursorFixture a;
    auto v = historyView();
    v.upload.original.target.name = "original";
    v.upload.original.target.parentId = driveNode;
    v.visibility.hiddenAt = UtcTime{};
    auto r = uploadHistoryResponse(v, rid);
    BOOST_REQUIRE(r);
    auto j = Json::parse(r.value().body);
    BOOST_CHECK_EQUAL(j["original_name"], "original");
    BOOST_CHECK_EQUAL(j["original_parent_id"], driveNode.toString());
    BOOST_CHECK_EQUAL(j["target_path"]["status"], "available");
    BOOST_CHECK(j["history_hidden_at"].is_string());
    for (auto name : { "generation", "location", "cleanup_pending", "pending_blob_id", "cancel_requested", "user_id" })
        BOOST_CHECK(!j.contains(name));
    v.targetPath = TargetPathUnavailable{};
    r = uploadHistoryLookupResponse(v, rid);
    BOOST_REQUIRE(r);
    j = Json::parse(r.value().body);
    BOOST_CHECK_EQUAL(j["items"].size(), 1);
    BOOST_CHECK(j["next_cursor"].is_null());
    BOOST_CHECK(j["items"][0]["target_path"]["segments"].is_null());
    auto q = "client_upload_id=" + operationId.toString();
    BOOST_REQUIRE(parseBrowseUploads(q + "&limit=1", a));
    for (auto extra : { "&cursor=bad", "&sort_by=name", "&sort_order=desc" }) BOOST_CHECK(!parseBrowseUploads(q + extra, a));
    auto trash = historicalTrashView();
    r = historicalTrashResponse(trash, rid);
    BOOST_REQUIRE(r);
    BOOST_CHECK(Json::parse(r.value().body)["original_path_segments"] == trash.originalPath.segments());
}
// 响应超限必须整页失败，以免游标越过客户端没有收到的条目。
BOOST_AUTO_TEST_CASE(responseByteBoundDoesNotTruncateOrAdvanceCursor) {
    CursorFixture a;
    auto value = historicalTrashView();
    std::vector<std::string> segments(127, std::string(255, 'x'));
    segments.push_back(value.entry.originalName);
    value.originalPath = SpacePath::parse(segments).value();
    BrowseTrashPage p;
    for (int i = 0; i < 17; ++i) p.items.push_back(value);
    p.next = listingCursor(driveUser, ListingScope::Trash, kTrashOrder, std::int64_t{ 0 }, driveTrash, uploadSpace);
    BOOST_CHECK(!browseTrashResponse(p, rid, a));
    BOOST_CHECK_EQUAL(p.items.size(), 17);
    p.items.erase(p.items.begin() + 1, p.items.end());
    auto r = browseTrashResponse(p, rid, a);
    BOOST_REQUIRE(r);
    auto j = Json::parse(r.value().body);
    BOOST_CHECK_EQUAL(j["items"].size(), 1);
    BOOST_CHECK(j["next_cursor"].is_string());
    p.items.clear();
    BOOST_CHECK(!browseTrashResponse(p, rid, a));
}
// 隐藏仅接受真值，还原只接受空对象，业务失败保留各自语义。
BOOST_AUTO_TEST_CASE(hideAndRestoreStrictBodiesAndErrorMapping) {
    const auto condition = TrashCondition{ driveTrash, Revision::from(3).value() };
    BOOST_CHECK(std::holds_alternative<RestoreOriginalPathCommand>(parseRestoreOriginalPath("{}", driveTrash, condition)));
    for (auto body : { "{\"parent_id\":null}", "{\"name\":\"x\"}", "[]", "null", "{}{}" })
        BOOST_CHECK(std::holds_alternative<ProtocolError>(parseRestoreOriginalPath(body, driveTrash, condition)));
    BOOST_CHECK(std::holds_alternative<HideUploadHistoryCommand>(parseHideUploadHistory("{\"hidden\":true}", uploadId)));
    for (auto body : { "{}", "{\"hidden\":false}", "{\"hidden\":1}", "{\"hidden\":true,\"hidden\":true}",
                       "{\"hidden\":true,\"x\":1}" })
        BOOST_CHECK(std::holds_alternative<ProtocolError>(parseHideUploadHistory(body, uploadId)));
    BOOST_CHECK_EQUAL(errorResponse(protocolError(ErrorCode::QueryLimitExceeded), rid).headers.statusCode(), 503);
    BOOST_CHECK_EQUAL(errorResponse(protocolError(ErrorCode::CommitOutcomeUnknown), rid).headers.statusCode(), 500);
}
// 分别往返各范围的查询绑定与排序位置，防止跨列表误用。
BOOST_AUTO_TEST_CASE(allCursorScopesRetainSortKeysAndBindings) {
    CursorFixture a;
    const auto search = listingCursor(driveUser, ListingScope::Search, kNodeOrder, std::string("家庭"), driveNode,
                                      uploadSpace, {}, {}, SearchText::parse("%_\\ ").value());
    auto wire = encodeListingCursor(search, a);
    BOOST_REQUIRE(wire);
    BOOST_CHECK(parseBrowseSearch("space_id=" + uploadSpace.toString() + "&q=%25_%5C%20&cursor=" + wire.value(), a));
    BOOST_CHECK(!parseBrowseSearch("space_id=" + uploadSpace.toString() + "&q=other&cursor=" + wire.value(), a));
    auto trash = listingCursor(driveUser, ListingScope::Trash, kTrashOrder, std::int64_t{ -1 }, driveTrash, uploadSpace, {}, driveNode);
    wire = encodeListingCursor(trash, a);
    BOOST_REQUIRE(wire);
    BOOST_CHECK(parseBrowseTrash(
        "space_id=" + uploadSpace.toString() + "&root_node_id=" + driveNode.toString() + "&cursor=" + wire.value(), a));
    BOOST_CHECK(!parseBrowseTrash("space_id=" + uploadSpace.toString() + "&cursor=" + wire.value(), a));
    const auto user = listingCursor(driveUser, ListingScope::Users,
                                    ListingOrder<UserSort>{ UserSort::DisplayName, SortDirection::Descending },
                                    std::string("家庭"), driveUser);
    wire = encodeListingCursor(user, a);
    BOOST_REQUIRE(wire);
    BOOST_CHECK(parseBrowseUsers("sort_by=display_name&sort_order=desc&cursor=" + wire.value(), a));
    const auto invite = listingCursor(
        driveUser, ListingScope::Invites, ListingOrder<InviteSort>{ InviteSort::RevokedAt, SortDirection::Descending },
        std::monostate{}, InviteId::parse(driveNode.toString()).value(), {}, {}, {}, {}, UtcTime{});
    wire = encodeListingCursor(invite, a);
    BOOST_REQUIRE(wire);
    BOOST_CHECK(parseBrowseInvites("sort_by=revoked_at&cursor=" + wire.value(), a));
    const auto upload = listingCursor(driveUser, ListingScope::Uploads,
                                      ListingOrder<UploadSort>{ UploadSort::CompletedAt, SortDirection::Ascending },
                                      std::monostate{}, uploadId);
    wire = encodeListingCursor(upload, a);
    BOOST_REQUIRE(wire);
    BOOST_CHECK(parseBrowseUploads("sort_by=completed_at&sort_order=asc&cursor=" + wire.value(), a));
    BOOST_CHECK(!parseBrowseUsers("cursor=" + wire.value(), a));
    for (auto value : { "00000000-0000-0000-0000-000000000000", "ABCDEF00-0000-4000-8000-000000000001", "bad" }) {
        auto j = payload();
        j["user_id"] = value;
        BOOST_CHECK(!decodes(signedPayload(j.dump(), a), a));
    }
}
// 同一上传或回收站快照经查询和变更路径应得到一致字段。
BOOST_AUTO_TEST_CASE(historyAndMutationShareExactlyTheSamePublicSerialization) {
    auto history = historyView();
    history.upload.original.target = { driveNode, "original.txt" };
    history.upload.target = { uploadParent, "changed.txt" };
    history.targetPath = SpacePath::parse({ "renamed ancestor", "changed.txt" }).value();
    auto mutation = uploadView();
    mutation.target = history.upload.target;
    mutation.presentation = { history.upload.original.target, {}, history.targetPath };
    for (bool unavailable : { false, true }) {
        if (unavailable) {
            history.targetPath = TargetPathUnavailable{};
            mutation.presentation.targetPath = TargetPathUnavailable{};
        }
        auto a = uploadHistoryResponse(history, rid), b = uploadCreatedResponse({ mutation, UploadCreateDisposition::Existing }, rid);
        BOOST_REQUIRE(a);
        BOOST_REQUIRE(b);
        BOOST_CHECK(Json::parse(a.value().body) == Json::parse(b.value().body));
    }
    auto trash = driveTrashView();
    auto a = historicalTrashResponse({ trash.instanceId, trash.entry, trash.originalPath }, rid), b = trashedNodeResponse(trash, rid);
    BOOST_REQUIRE(a);
    BOOST_REQUIRE(b);
    BOOST_CHECK(Json::parse(a.value().body) == Json::parse(b.value().body));
    BOOST_CHECK(Json::parse(b.value().body)["original_path_segments"] == Json::array({ "ancestor", "家庭" }));
    trash.originalPath = SpacePath::parse({ "wrong" }).value();
    BOOST_CHECK(!trashedNodeResponse(trash, rid));
    mutation.presentation.targetPath = SpacePath::parse({ "wrong" }).value();
    BOOST_CHECK(!uploadCreatedResponse({ mutation, UploadCreateDisposition::Existing }, rid));
    mutation.presentation.targetPath = SpacePath::parse({}).value();
    BOOST_CHECK(!uploadCompleteResponse({ mutation, UploadCompleteDisposition::Accepted }, rid));
}
