// 验证身份字段、邀请期限和账户与节点快照的公开表示。

#define BOOST_TEST_MODULE IdentityProtocol
#include <anof/transport/http/BrowseResponse.h>
#include <anof/transport/http/IdentityRequest.h>
#include <anof/transport/http/IdentityResponse.h>

#include "HttpTestSupport.h"
using namespace anof::http::testing;
#include <muduox/net/Buffer.h>

#include <boost/test/unit_test.hpp>
#include <limits>
#include <nlohmann/json.hpp>
#include <type_traits>

using namespace anof;
using namespace anof::http;
using namespace muduox::net;
using Json = nlohmann::json;
namespace {
CursorFixture cursors;
const std::string userId = "40000000-0000-4000-8000-000000000001";
const std::string spaceId = "10000000-0000-4000-8000-000000000001";
const std::string parentId = "20000000-0000-4000-8000-000000000001";
const std::string nodeId = "30000000-0000-4000-8000-000000000001";
const std::string inviteId = "50000000-0000-4000-8000-000000000001";
const std::string token(43, 'A');
const std::string inviteToken = "anof_invite_" + token;
const std::string timestamp = "2026-10-08T08:00:00.000000Z";
RequestId requestId() { return RequestId::parse(inviteId).value(); }
AuthenticationSource source() { return AuthenticationSource::ipv4({ 127, 0, 0, 1 }); }
UtcTime timeValue() { return UtcTime(std::chrono::seconds(1791446400)); }
UserProfile user() {
    return { UserId::parse(userId).value(), LoginName::parse("alice").value(), DisplayName::parse("家庭").value(), UserRole::Member, true,
             AuthEpoch::from(7).value(), Revision::from(9).value(), timeValue(), timeValue() };
}
InviteInfo invite() {
    return { InviteId::parse(inviteId).value(),
             UserId::parse(userId).value(),
             timeValue(),
             timeValue() + std::chrono::hours(24),
             InviteUseLimit::from(10).value(),
             InviteUseCount::from(2).value(),
             std::nullopt };
}
NodeDetails node() {
    return { { NodeId::parse(nodeId).value(), SpaceId::parse(spaceId).value(), NodeId::parse(parentId).value(), "家庭",
               UserId::parse(userId).value(), Revision::from(9).value(), timeValue(), timeValue() },
             DirectoryContent{} };
}
auto childrenCursor() {
    return listingCursor(UserId::parse(userId).value(), ListingScope::Children, kNodeOrder, std::string("家庭"),
                         NodeId::parse(nodeId).value(), SpaceId::parse(spaceId).value(),
                         NodeId::parse(parentId).value());
}
auto inviteCursor() {
    return listingCursor(UserId::parse(userId).value(), ListingScope::Invites, kInviteOrder,
                         timeValue().time_since_epoch().count(), InviteId::parse(inviteId).value(), {}, {}, {}, {},
                         timeValue());
}
Json registerBody() {
    return { { "login", "Alice" },
             { "display_name", "家庭" },
             { "password", "example-only-password" },
             { "invite_token", inviteToken } };
}
Json loginBody() { return { { "login", "Alice" }, { "password", "example-only-password" }, { "credential_mode", "bearer" } }; }
template <typename T>
void invalid(const Parsed<T>& result, ProtocolError expected = ProtocolError::InvalidArgument) {
    BOOST_REQUIRE(std::holds_alternative<ProtocolError>(result));
    BOOST_CHECK(std::get<ProtocolError>(result) == expected);
}
void headers(const JsonResponse& response, int status) {
    BOOST_CHECK_EQUAL(static_cast<int>(response.headers.statusCode()), status);
    BOOST_CHECK_EQUAL(response.headers.headers().getSingle("X-Request-ID").value, requestId().toString());
    BOOST_CHECK_EQUAL(response.headers.headers().getSingle("Cache-Control").value, "no-store");
    BOOST_CHECK(!response.headers.headers().contains("Set-Cookie"));
    BOOST_CHECK(!response.headers.headers().contains("Location"));
    if (status != 204) BOOST_CHECK_EQUAL(response.headers.headers().getSingle("Content-Type").value, "application/json");
}
Json body(const Result<JsonResponse>& output) {
    BOOST_REQUIRE(output);
    return Json::parse(output.value().body);
}
}  // namespace

// 输入缓冲释放后命令仍持有密码和邀请码，仅登录名按规则规范化。
BOOST_AUTO_TEST_CASE(commandsOwnSecretsAndNormalizeLoginOnly) {
    static_assert(!std::is_copy_constructible_v<RegisterCommand>);
    static_assert(!std::is_copy_constructible_v<LoginCommand>);
    auto input = registerBody();
    input["display_name"] = " 家庭 ";
    input["password"] = "..password..";
    auto text = input.dump();
    auto parsed = parseRegisterJson(text, source());
    text.assign(text.size(), 'x');
    BOOST_REQUIRE(std::holds_alternative<RegistrationRequest>(parsed));
    const auto& command = std::get<RegistrationRequest>(parsed).command;
    BOOST_CHECK_EQUAL(command.login.value(), "alice");
    BOOST_CHECK_EQUAL(command.displayName.value(), " 家庭 ");
    BOOST_CHECK_EQUAL(command.password.view(), "..password..");
    BOOST_CHECK_EQUAL(command.invite.view(), inviteToken);
    BOOST_CHECK(command.source == source());
    auto login = parseLoginJson(loginBody().dump(), source());
    BOOST_REQUIRE(std::holds_alternative<LoginCommand>(login));
    BOOST_CHECK(std::get<LoginCommand>(login).mode == CredentialMode::Bearer);
    BOOST_CHECK(std::get<LoginCommand>(login).source == source());
}
// 拒绝身份对象的错误层级和字段类型。
BOOST_AUTO_TEST_CASE(identityJsonStructureAndFieldTypes) {
    for (const auto& input : { "", "null", "[]", "42", "{}", "{}{}", "/*x*/{}", "{", "{\"login\":null}" }) {
        invalid(parseRegisterJson(input, source()));
        invalid(parseLoginJson(input, source()));
    }
    for (const auto& name : { "login", "password", "credential_mode" }) {
        for (const Json& value : { Json(nullptr), Json(true), Json(1), Json(1.5), Json::array(), Json::object() }) {
            auto input = loginBody();
            input[name] = value;
            invalid(parseLoginJson(input.dump(), source()));
        }
        auto input = loginBody();
        input.erase(name);
        invalid(parseLoginJson(input.dump(), source()));
    }
    for (const auto& name : { "login", "display_name", "password", "invite_token" }) {
        auto input = registerBody();
        input.erase(name);
        invalid(parseRegisterJson(input.dump(), source()));
        input = registerBody();
        input[name] = false;
        invalid(parseRegisterJson(input.dump(), source()));
    }
    auto text = loginBody().dump();
    text.pop_back();
    for (const auto& extra : { ",\"login\":\"alice\"}", ",\"log\\u0069n\":\"alice\"}", ",\"request_id\":\"x\"}",
                               ",\"source\":\"127.0.0.1\"}" })
        invalid(parseLoginJson(text + extra, source()));
    text = registerBody().dump();
    text.pop_back();
    invalid(parseRegisterJson(text + ",\"invite_token\":\"" + inviteToken + "\"}", source()));
    for (const auto& mode : { "Bearer", "invalid", "", " bearer" }) {
        auto input = loginBody();
        input["credential_mode"] = mode;
        invalid(parseLoginJson(input.dump(), source()));
    }
}
// 限制解码后的字节数并拒绝不完整的 Unicode。
BOOST_AUTO_TEST_CASE(decodedByteLimitsAndInvalidUnicode) {
    for (std::size_t size : { 7U, 8U, 64U, 65U }) {
        auto input = loginBody();
        input["password"] = std::string(size, 'p');
        const auto result = parseLoginJson(input.dump(), source());
        BOOST_CHECK_EQUAL(std::holds_alternative<LoginCommand>(result), size >= 8 && size <= 64);
    }
    auto input = registerBody();
    std::string display;
    for (int i = 0; i < 42; ++i) display += "中";
    input["display_name"] = display + "ab";
    BOOST_CHECK(std::holds_alternative<RegistrationRequest>(parseRegisterJson(input.dump(), source())));
    input["display_name"] = display + "中";
    invalid(parseRegisterJson(input.dump(), source()));
    for (const auto& password : { std::string("12345678901\0", 12), std::string(7, 'p') }) {
        input = registerBody();
        input["password"] = password;
        invalid(parseRegisterJson(input.dump(), source()));
    }
    input = registerBody();
    input["password"] = "中文中文";
    invalid(parseRegisterJson(input.dump(), source()));
    input["password"] = "中文中";
    invalid(parseRegisterJson(input.dump(), source()));
    for (const auto& login : { "ab", "1alice", " alice", "álîce", "alice!" }) {
        input = registerBody();
        input["login"] = login;
        invalid(parseRegisterJson(input.dump(), source()));
    }
    for (const auto& inviteText : { token, inviteToken + "=", "anof_invite_" + std::string(42, 'A') + "B" }) {
        input = registerBody();
        input["invite_token"] = inviteText;
        invalid(parseRegisterJson(input.dump(), source()));
    }
    for (const auto& bad : { std::string("\\ud800"), std::string("\xc0\xaf", 2) }) {
        invalid(parseLoginJson("{\"login\":\"alice\",\"password\":\"" + bad + "\",\"credential_mode\":\"bearer\"}", source()));
    }
    auto escaped = loginBody().dump();
    const auto position = escaped.find("example-only-password");
    escaped.replace(position, 21, "\\u0070assword");
    BOOST_CHECK(std::holds_alternative<LoginCommand>(parseLoginJson(escaped, source())));
}
// 超过容量或出现嵌套对象时解析失败。
BOOST_AUTO_TEST_CASE(jsonSizeAndNestingAreBounded) {
    for (const auto& original : { registerBody().dump(), loginBody().dump(), std::string("{}") }) {
        auto input = original;
        input.resize(kMaxJsonBytes, ' ');
        if (original == "{}")
            BOOST_CHECK(std::holds_alternative<CreateInviteCommand>(parseCreateInviteJson(input)));
        else if (original.find("display_name") != std::string::npos)
            BOOST_CHECK(std::holds_alternative<RegistrationRequest>(parseRegisterJson(input, source())));
        else
            BOOST_CHECK(std::holds_alternative<LoginCommand>(parseLoginJson(input, source())));
        input += ' ';
        invalid(parseRegisterJson(input, source()), ProtocolError::RequestTooLarge);
        invalid(parseLoginJson(input, source()), ProtocolError::RequestTooLarge);
        invalid(parseCreateInviteJson(input), ProtocolError::RequestTooLarge);
    }
    for (std::size_t depth : { 2U, 32U, 33U, 10000U }) {
        const auto input = "{\"password\":" + std::string(depth, '[') + "0" + std::string(depth, ']') + "}";
        invalid(parseRegisterJson(input, source()));
        invalid(parseLoginJson(input, source()));
    }
}
// 邀请次数和有效期既要覆盖默认值也要拒绝越界整数。
BOOST_AUTO_TEST_CASE(inviteDefaultsAndIntegerBounds) {
    auto parsed = parseCreateInviteJson("{}");
    BOOST_REQUIRE(std::holds_alternative<CreateInviteCommand>(parsed));
    BOOST_CHECK_EQUAL(std::get<CreateInviteCommand>(parsed).maxUses.value(), 1);
    BOOST_CHECK_EQUAL(std::get<CreateInviteCommand>(parsed).validFor.value(), 604800);
    for (auto uses : { 1, 10000 })
        for (auto lifetime : { 1, 2592000 }) {
            parsed = parseCreateInviteJson(Json{ { "max_uses", uses }, { "valid_for_seconds", lifetime } }.dump());
            BOOST_REQUIRE(std::holds_alternative<CreateInviteCommand>(parsed));
            BOOST_CHECK_EQUAL(std::get<CreateInviteCommand>(parsed).maxUses.value(), uses);
            BOOST_CHECK_EQUAL(std::get<CreateInviteCommand>(parsed).validFor.value(), lifetime);
        }
    for (const auto& text :
         { "", "null", "[]", "{\"max_uses\":0}", "{\"max_uses\":10001}", "{\"valid_for_seconds\":2592001}",
           "{\"max_uses\":-1}", "{\"max_uses\":1.0}", "{\"max_uses\":1e0}", "{\"max_uses\":true}",
           "{\"max_uses\":\"1\"}", "{\"max_uses\":18446744073709551615}", "{\"max_uses\":18446744073709551616}",
           "{\"max_uses\":1,\"max_uses\":2}", "{\"expires_at\":\"x\"}" })
        invalid(parseCreateInviteJson(text));
}
// 分别检查无正文定界和路径标识。
BOOST_AUTO_TEST_CASE(anonymousCredentialsBodylessFramingAndPathIds) {
    HttpHeaders head;
    BOOST_CHECK(!validateBodylessHeaders(head));
    for (const auto& length : { "0", "00", "\t0 " }) {
        head.clear();
        head.append("Content-Length", length);
        BOOST_CHECK(!validateBodylessHeaders(head));
    }
    for (const auto& length : { "", "1", "-0", "+0", "0,0", "1e0" }) {
        head.clear();
        head.append("Content-Length", length);
        BOOST_CHECK(validateBodylessHeaders(head).has_value());
    }
    head.clear();
    head.append("Content-Length", "0");
    head.append("content-length", "0");
    BOOST_CHECK(validateBodylessHeaders(head).has_value());
    for (const auto& name : { "Transfer-Encoding", "Trailer" }) {
        head.clear();
        head.append(name, "");
        BOOST_CHECK(validateBodylessHeaders(head).has_value());
    }
    BOOST_CHECK(!validateNoQuery(""));
    BOOST_CHECK(!validateNoQuery("?"));
    for (const auto& query : { "?x=1", "limit=1", "=", "%zz", "#fragment" }) BOOST_CHECK(validateNoQuery(query).has_value());
    BOOST_CHECK(std::holds_alternative<GetNodeCommand>(parseGetNode(nodeId)));
    BOOST_CHECK(std::holds_alternative<RevokeInviteCommand>(parseRevokeInvite(inviteId)));
    const std::string upper = "AAAAAAAA-0000-4000-8000-000000000001";
    BOOST_CHECK_EQUAL(std::get<GetNodeCommand>(parseGetNode(upper)).id.toString(), "aaaaaaaa-0000-4000-8000-000000000001");
    for (const auto& bad : { "", "bad", "00000000-0000-0000-0000-000000000000", "%34" }) {
        invalid(parseGetNode(bad));
        invalid(parseRevokeInvite(bad));
    }
}
// 限流来源按连接声明的地址族解释，不能跨族猜测。
BOOST_AUTO_TEST_CASE(authenticationSourceUsesDeclaredPeerFamilyOnly) {
    HttpRequestMetadata metadata;
    invalid(readAuthenticationSource(metadata), ProtocolError::InternalError);
    metadata.connection.local = HttpEndpoint{ HttpEndpoint::Family::IPv4, "127.0.0.1", 80, 0 };
    invalid(readAuthenticationSource(metadata), ProtocolError::InternalError);
    metadata.connection.peer = HttpEndpoint{ HttpEndpoint::Family::IPv4, "127.0.0.1", 100, 0 };
    auto first = readAuthenticationSource(metadata);
    BOOST_REQUIRE(std::holds_alternative<AuthenticationSource>(first));
    BOOST_CHECK(std::get<AuthenticationSource>(first) == source());
    metadata.connection.peer->port = 200;
    BOOST_CHECK(std::get<AuthenticationSource>(readAuthenticationSource(metadata)) == source());
    metadata.connection.peer = HttpEndpoint{ HttpEndpoint::Family::IPv6, "::ffff:127.0.0.1", 300, 0 };
    BOOST_CHECK(std::get<AuthenticationSource>(readAuthenticationSource(metadata)) == source());
    metadata.connection.peer->ip = "2001:db8::1";
    BOOST_CHECK(std::holds_alternative<AuthenticationSource>(readAuthenticationSource(metadata)));
    for (const auto& bad : { std::string("127.0.0.1"), std::string("[::1]"), std::string("::1%lo"),
                             std::string("::1\0bad", 7), std::string{} }) {
        metadata.connection.peer->ip = bad;
        invalid(readAuthenticationSource(metadata), ProtocolError::InternalError);
    }
    metadata.connection.peer = HttpEndpoint{ HttpEndpoint::Family::IPv4, "::1", 0, 0 };
    invalid(readAuthenticationSource(metadata), ProtocolError::InternalError);
    metadata.connection.peer->ip = "127.000.0.1";
    invalid(readAuthenticationSource(metadata), ProtocolError::InternalError);
}

// 邀请页的 UTC 时间应在历法边界正确往返。
BOOST_AUTO_TEST_CASE(invitePageFormatsUtcCalendarBoundaries) {
    for (const auto& [micros, expected] : std::initializer_list<std::pair<std::int64_t, const char*>>{
             { -62135596800000000LL, "0001-01-01T00:00:00.000000Z" },
             { -1, "1969-12-31T23:59:59.999999Z" },
             { 0, "1970-01-01T00:00:00.000000Z" },
             { 951782400123456LL, "2000-02-29T00:00:00.123456Z" },
             { 253402300799999999LL, "9999-12-31T23:59:59.999999Z" } }) {
        const auto page = browseInvitesResponse({ UtcTime(std::chrono::microseconds(micros)), { {}, {} } }, requestId(), cursors);
        BOOST_REQUIRE(page);
        BOOST_CHECK_EQUAL(body(page)["as_of"].get<std::string>(), expected);
    }
}
// 用户档案和登录结果不得暴露内部认证字段。
BOOST_AUTO_TEST_CASE(userAndLoginRepresentationsDoNotExposeInternalFields) {
    const auto registered = registeredUserResponse(user(), requestId());
    const auto json = body(registered);
    headers(registered.value(), 201);
    BOOST_CHECK(!registered.value().headers.headers().contains("ETag"));
    BOOST_CHECK_EQUAL(json.size(), 8);
    BOOST_CHECK_EQUAL(json["id"].get<std::string>(), userId);
    BOOST_CHECK_EQUAL(json["login"].get<std::string>(), "alice");
    BOOST_CHECK_EQUAL(json["display_name"].get<std::string>(), "家庭");
    BOOST_CHECK_EQUAL(json["role"].get<std::string>(), "member");
    BOOST_CHECK_EQUAL(json["revision"].get<std::string>(), "9");
    BOOST_CHECK_EQUAL(json["created_at"].get<std::string>(), timestamp);
    for (const auto& secret :
         { "auth_epoch", "password_version", "password_hash", "digest", "access_token", "session" })
        BOOST_CHECK(!json.contains(secret));
    auto admin = user();
    admin.role = UserRole::Administrator;
    const auto current = userProfileResponse(admin, requestId());
    BOOST_CHECK_EQUAL(body(current)["role"].get<std::string>(), "administrator");
    headers(current.value(), 200);
    BOOST_CHECK_EQUAL(current.value().headers.headers().getSingle("ETag").value, "\"user-" + userId + "-9\"");
    LoginResult login{ SecretToken::session(token).value(), timeValue(), user() };
    const auto loggedIn = loginResponse(std::move(login), requestId());
    const auto loginJson = body(loggedIn);
    headers(loggedIn.value(), 201);
    BOOST_CHECK_EQUAL(loginJson.size(), 4);
    BOOST_CHECK(loginJson["user"] == json);
    BOOST_CHECK_EQUAL(loginJson["access_token"].get<std::string>(), token);
    BOOST_CHECK_EQUAL(loginJson["token_type"].get<std::string>(), "Bearer");
    BOOST_CHECK_EQUAL(loginJson["expires_at"].get<std::string>(), timestamp);
    BOOST_CHECK(login.accessToken.view().empty());
    auto badUser = user();
    badUser.createdAt = UtcTime(std::chrono::microseconds(std::numeric_limits<std::int64_t>::max()));
    BOOST_CHECK(!registeredUserResponse(badUser, requestId()));
    BOOST_CHECK(!loginResponse({ SecretToken::session(token).value(), timeValue(), badUser }, requestId()));
    BOOST_CHECK(!loginResponse({ SecretToken::invite(inviteToken).value(), timeValue(), user() }, requestId()));
}
// 邀请码只出现在获准的秘密响应中，空成功不带表示。
BOOST_AUTO_TEST_CASE(inviteCreationListingAndEmptyResponses) {
    auto created = createdInviteResponse({ invite(), SecretToken::invite(inviteToken).value() }, requestId());
    const auto json = body(created);
    headers(created.value(), 201);
    BOOST_CHECK_EQUAL(json.size(), 2);
    BOOST_CHECK_EQUAL(json["token"].get<std::string>(), inviteToken);
    BOOST_CHECK_EQUAL(json["invite"].size(), 7);
    BOOST_CHECK(json["invite"]["max_uses"].is_number_integer());
    BOOST_CHECK_EQUAL(json["invite"]["used_count"].get<int>(), 2);
    BOOST_CHECK(json["invite"]["revoked_at"].is_null());
    auto info = invite();
    info.revokedAt = timeValue();
    auto page = browseInvitesResponse({ timeValue(), { { info }, inviteCursor() } }, requestId(), cursors);
    const auto listed = body(page);
    headers(page.value(), 200);
    BOOST_CHECK_EQUAL(listed["items"][0]["revoked_at"].get<std::string>(), timestamp);
    BOOST_CHECK(page.value().body.find(inviteToken) == std::string::npos);
    BOOST_CHECK(!listed["items"][0].contains("token"));
    BOOST_CHECK(!listed["items"][0].contains("digest"));
    BOOST_CHECK((decodeListingCursor<InviteSort, InviteId>(listed["next_cursor"].get<std::string>(), cursors)));
    const auto empty = body(browseInvitesResponse({}, requestId(), cursors));
    BOOST_CHECK(empty["items"].is_array() && empty["items"].empty());
    BOOST_CHECK(empty["next_cursor"].is_null());
    BOOST_CHECK(!browseInvitesResponse({ timeValue(), { {}, inviteCursor() } }, requestId(), cursors));
    auto mismatched = inviteCursor();
    mismatched.binding.inviteAsOf = timeValue() + std::chrono::seconds(1);
    BOOST_CHECK(!browseInvitesResponse({ timeValue(), { { info }, mismatched } }, requestId(), cursors));
    BOOST_CHECK(!createdInviteResponse({ info, SecretToken::session(token).value() }, requestId()));
    auto output = noContentResponse(requestId());
    headers(output, 204);
    BOOST_CHECK(output.body.empty());
    BOOST_CHECK(!output.headers.headers().contains("Content-Type"));
    Buffer wire;
    BOOST_REQUIRE(output.buffered(false).appendToBuffer(&wire, HttpRequest::kHttp11, HttpRequest::kDelete));
    const auto bytes = wire.retrieveAllAsString();
    BOOST_CHECK(bytes.find("HTTP/1.1 204 No Content\r\n") == 0);
    BOOST_CHECK(bytes.substr(bytes.find("\r\n\r\n") + 4).empty());
}
// 按节点类型检查专属字段、标签和大整数精度。
BOOST_AUTO_TEST_CASE(nodeKindsEtagsAndLargeDecimalValues) {
    auto value = node();
    auto output = nodeResponse(value, requestId());
    auto json = body(output);
    headers(output.value(), 200);
    BOOST_CHECK_EQUAL(json.size(), 9);
    BOOST_CHECK_EQUAL(json["kind"].get<std::string>(), "directory");
    BOOST_CHECK(!json.contains("size") && !json.contains("sha256"));
    BOOST_CHECK_EQUAL(json["etag"].get<std::string>(), output.value().headers.headers().getSingle("ETag").value);
    value.metadata.parentId.reset();
    value.metadata.name.clear();
    json = body(nodeResponse(value, requestId()));
    BOOST_CHECK(json["parent_id"].is_null());
    BOOST_CHECK_EQUAL(json["name"].get<std::string>(), "");
    value.metadata.name = "root";
    BOOST_CHECK(!nodeResponse(value, requestId()));
    value = node();
    value.content = FileContentMetadata{ ByteCount::from(std::numeric_limits<std::int64_t>::max()).value(), { 0xab, 0xcd, 0xef } };
    json = body(nodeResponse(value, requestId()));
    BOOST_CHECK_EQUAL(json.size(), 11);
    BOOST_CHECK_EQUAL(json["kind"].get<std::string>(), "file");
    BOOST_CHECK_EQUAL(json["size"].get<std::string>(), "9223372036854775807");
    BOOST_CHECK_EQUAL(json["sha256"].get<std::string>(), "abcdef" + std::string(58, '0'));
    value.metadata.parentId.reset();
    value.metadata.name.clear();
    BOOST_CHECK(!nodeResponse(value, requestId()));
    value = node();
    value.metadata.name = std::string(256, 'x');
    BOOST_CHECK(!nodeResponse(value, requestId()));
}
// 空间额度使用字符串计量，所有者关系须与空间类型一致。
BOOST_AUTO_TEST_CASE(spaceQuotasAreDecimalAndOwnershipShapeIsChecked) {
    const QuotaDelta limit{ ByteCount::from(std::numeric_limits<std::int64_t>::max()).value(), NodeCount::from(100).value() };
    const QuotaDelta zero{ ByteCount::from(0).value(), NodeCount::from(0).value() };
    const QuotaSnapshot quota{ { limit, zero, zero }, Revision::from(1).value() };
    const auto privateId = SpaceId::parse("10000000-0000-4000-8000-000000000002").value();
    std::vector<SpaceView> spaces{
        { { privateId, SpaceKind::Private, UserId::parse(userId).value(), NodeId::parse(parentId).value() }, quota, std::nullopt },
        { { SpaceId::parse(spaceId).value(), SpaceKind::Public, std::nullopt, NodeId::parse(nodeId).value() }, quota, quota }
    };
    const auto output = spacesResponse(spaces, requestId());
    const auto json = body(output);
    headers(output.value(), 200);
    BOOST_CHECK(!output.value().headers.headers().contains("ETag"));
    BOOST_CHECK_EQUAL(json["items"].size(), 2);
    BOOST_CHECK_EQUAL(json["items"][0]["id"].get<std::string>(), spaceId);
    BOOST_CHECK(json["items"][0]["owner_id"].is_null());
    BOOST_CHECK(json["items"][0]["my_contribution_quota"].is_object());
    BOOST_CHECK_EQUAL(json["items"][1]["owner_id"].get<std::string>(), userId);
    BOOST_CHECK(json["items"][1]["my_contribution_quota"].is_null());
    BOOST_CHECK_EQUAL(json["items"][0]["quota"]["limit"]["bytes"].get<std::string>(), "9223372036854775807");
    BOOST_CHECK_EQUAL(json["items"][0]["quota"]["used"]["bytes"].get<std::string>(), "0");
    BOOST_CHECK_EQUAL(json["items"][0]["quota"]["revision"].get<std::string>(), "1");
    spaces[1].myContribution.reset();
    BOOST_CHECK(!spacesResponse(spaces, requestId()));
    spaces[1].myContribution = quota;
    spaces[0].space.ownerId.reset();
    BOOST_CHECK(!spacesResponse(spaces, requestId()));
    spaces.clear();
    BOOST_CHECK(!spacesResponse(spaces, requestId()));
}
// 页条数和序列化后的总字节数都要受限。
BOOST_AUTO_TEST_CASE(pageSizeAndResponseStorageBounds) {
    const auto empty = body(browseNodesResponse({}, requestId(), cursors));
    BOOST_CHECK(empty["items"].is_array() && empty["items"].empty());
    BOOST_CHECK(empty["next_cursor"].is_null());
    auto page = BrowseNodePage{ { node() }, childrenCursor() };
    auto output = browseNodesResponse(page, requestId(), cursors);
    auto json = body(output);
    BOOST_CHECK((decodeListingCursor<NodeSort, NodeId>(json["next_cursor"].get<std::string>(), cursors)));
    BOOST_CHECK(!output.value().headers.headers().contains("ETag"));
    page.next->binding.parent = NodeId::parse(nodeId).value();
    BOOST_CHECK(!browseNodesResponse(page, requestId(), cursors));
    page.next.reset();
    page.items.clear();
    for (unsigned i = 0; i < 200; ++i) {
        auto value = node();
        value.metadata.name = std::string(250, '"') + std::to_string(1000 + i);
        value.content = FileContentMetadata{ ByteCount::from(1099511627776LL).value(), {} };
        page.items.push_back(std::move(value));
    }
    output = browseNodesResponse(page, requestId(), cursors);
    BOOST_REQUIRE(output);
    BOOST_CHECK(output.value().body.size() > kMaxJsonBytes);
    BOOST_CHECK(output.value().body.size() < kMaxIdentityResponseBytes);
    BOOST_CHECK_EQUAL(body(output)["items"].size(), 200);
    page.items.push_back(node());
    BOOST_CHECK(!browseNodesResponse(page, requestId(), cursors));
    InviteListingPage invites;
    invites.page.items.assign(200, invite());
    BOOST_CHECK(browseInvitesResponse(invites, requestId(), cursors));
    invites.page.items.push_back(invite());
    BOOST_CHECK(!browseInvitesResponse(invites, requestId(), cursors));
}
// 应用错误和同步投递拒绝保留各自的公开含义。
BOOST_AUTO_TEST_CASE(newErrorsAndSubmissionRejectionsRemainDistinct) {
    struct Case {
        ErrorCode error;
        int status;
        const char* code;
    };
    for (const auto& entry : { Case{ ErrorCode::InvalidCredentials, 401, "INVALID_CREDENTIALS" },
                               Case{ ErrorCode::AccountDisabled, 403, "ACCOUNT_DISABLED" },
                               Case{ ErrorCode::LoginConflict, 409, "LOGIN_CONFLICT" },
                               Case{ ErrorCode::InviteUnavailable, 409, "INVITE_UNAVAILABLE" },
                               Case{ ErrorCode::UserLimitReached, 409, "USER_LIMIT_REACHED" },
                               Case{ ErrorCode::Forbidden, 403, "FORBIDDEN" },
                               Case{ ErrorCode::PreconditionFailed, 412, "PRECONDITION_FAILED" },
                               Case{ ErrorCode::PreconditionRequired, 428, "PRECONDITION_REQUIRED" },
                               Case{ ErrorCode::RateLimited, 429, "RATE_LIMITED" },
                               Case{ ErrorCode::SessionLimitReached, 409, "SESSION_LIMIT_REACHED" },
                               Case{ ErrorCode::CommitOutcomeUnknown, 500, "COMMIT_OUTCOME_UNKNOWN" } }) {
        const auto output = errorResponse(protocolError(entry.error), requestId());
        headers(output, entry.status);
        const auto json = Json::parse(output.body);
        BOOST_CHECK_EQUAL(json["error"]["code"].get<std::string>(), entry.code);
        BOOST_CHECK_EQUAL(json["error"].size(), 4);
        BOOST_CHECK(json["error"]["details"].is_object() && json["error"]["details"].empty());
        BOOST_CHECK(output.body.find(token) == std::string::npos);
        BOOST_CHECK(output.body.find("password") == std::string::npos);
        BOOST_CHECK(output.body.find("rollback") == std::string::npos);
        Buffer wire;
        BOOST_REQUIRE(output.buffered(false).appendToBuffer(&wire, HttpRequest::kHttp11, HttpRequest::kPost));
        BOOST_CHECK(wire.retrieveAllAsString().find("HTTP/1.1 " + std::to_string(entry.status) + " ") == 0);
    }
    for (const auto& entry :
         { std::pair{ SubmitError::RateLimited, 429 }, std::pair{ SubmitError::QueueFull, 503 },
           std::pair{ SubmitError::Stopping, 503 }, std::pair{ SubmitError::InternalError, 500 } }) {
        const auto output = errorResponse(protocolError(entry.first), requestId());
        headers(output, entry.second);
        BOOST_CHECK_EQUAL(Json::parse(output.body)["error"]["code"].get<std::string>(),
                          entry.second == 429   ? "RATE_LIMITED"
                          : entry.second == 503 ? "TEMPORARILY_UNAVAILABLE"
                                                : "INTERNAL_ERROR");
    }
    const auto unauthenticated = errorResponse(protocolError(ErrorCode::Unauthenticated), requestId());
    BOOST_CHECK_EQUAL(unauthenticated.headers.headers().getSingle("WWW-Authenticate").value, "Bearer realm=\"anof\"");
}
// 按密码字节策略核对注册输入边界，避免隐式截断。
BOOST_AUTO_TEST_CASE(passwordPolicyAllBytesAndRegistrationBoundaries) {
    const std::string allowed = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789.:@$!%*#_-~?&^";
    for (unsigned byte = 0; byte < 256; ++byte) {
        auto input = loginBody();
        std::string password(8, 'a');
        password[3] = static_cast<char>(byte);
        // JSON can only carry valid UTF-8; encode disallowed high bytes as Unicode code points.
        if (byte >= 128) {
            password = std::string("aaaaaaa") + char(0xc0 | (byte >> 6)) + char(0x80 | (byte & 63));
        }
        input["password"] = password;
        auto parsed = parseLoginJson(input.dump(), source());
        BOOST_CHECK_EQUAL(std::holds_alternative<LoginCommand>(parsed), allowed.find(static_cast<char>(byte)) != std::string::npos);
    }
    for (std::size_t n : { 7U, 8U, 64U, 65U }) {
        auto input = registerBody();
        input["password"] = std::string(n, 'a');
        BOOST_CHECK_EQUAL(std::holds_alternative<RegistrationRequest>(parseRegisterJson(input.dump(), source())), n >= 8 && n <= 64);
    }
    for (auto password : { " password", "password ", "pass word", "pass\tword", "pass\\word", "pass\"word" }) {
        auto input = loginBody();
        input["password"] = password;
        invalid(parseLoginJson(input.dump(), source()));
    }
}

// 从响应生成时刻向下取整，覆盖非默认期限、亚秒余量和过期交付。
BOOST_AUTO_TEST_CASE(cookieLifetimeUsesRemainingWholeSeconds) {
    const auto expires = timeValue() + std::chrono::hours(48);
    for (auto [elapsed, seconds] : { std::pair{ 0, 172800 }, { 1, 172799 }, { 172800, 0 }, { 172801, 0 } }) {
        const auto now = timeValue() + std::chrono::seconds(elapsed);
        auto result = cookieLoginResponse({ SecretToken::session(token).value(), expires, user() }, requestId(), now);
        BOOST_REQUIRE(result);
        auto header = result.value().headers.headers().getSingle("Set-Cookie").value;
        BOOST_CHECK(header.find("Max-Age=" + std::to_string(seconds)) != std::string_view::npos);
    }
    auto result = cookieLoginResponse({ SecretToken::session(token).value(), expires, user() }, requestId(),
                                      expires - std::chrono::microseconds(999999));
    BOOST_REQUIRE(result);
    BOOST_CHECK(result.value().headers.headers().getSingle("Set-Cookie").value.find("Max-Age=0") != std::string_view::npos);
}

// 列表可超过调低后的签发上限，但不能截短、重复标识或丢失唯一的当前登录。
BOOST_AUTO_TEST_CASE(sessionSnapshotChecksOrderAndBound) {
    const auto origin = anof::testing::ActivityFixture{}.desktop;
    ActiveSessionList list{ {}, ActiveSessionLimit::from(1).value() };
    for (int i = 0; i < 128; ++i) {
        auto id = SessionId::parse("40000000-0000-4000-8000-000000000" + std::to_string(100 + i)).value();
        list.items.push_back({ id, CredentialMode::Cookie, timeValue(), timeValue() + std::chrono::hours(24), i == 0, origin });
    }
    list.items[0].origin.reset();
    BOOST_CHECK(!sessionListResponse(list, requestId()));
    list.items[0].origin = origin;
    auto result = sessionListResponse(list, requestId());
    BOOST_REQUIRE(result);
    BOOST_CHECK_EQUAL(Json::parse(result.value().body)["items"].size(), 128u);
    std::swap(list.items[0], list.items[1]);
    BOOST_CHECK(!sessionListResponse(list, requestId()));
    std::swap(list.items[0], list.items[1]);
    list.items.back().current = true;
    BOOST_CHECK(!sessionListResponse(list, requestId()));
    list.items.back().current = false;
    list.items.front().current = false;
    BOOST_CHECK(!sessionListResponse(list, requestId()));
    list.items.front().current = true;
    list.items.push_back({ SessionId::parse(inviteId).value(), CredentialMode::Bearer, timeValue(),
                           timeValue() + std::chrono::hours(24), false, origin });
    BOOST_CHECK(!sessionListResponse(list, requestId()));
    list.items.pop_back();
    list.items[1].id = list.items[0].id;
    BOOST_CHECK(!sessionListResponse(list, requestId()));
}

// 浏览器与平台独立识别，优先使用具体标记，重复或超长头不采信任何片段。
BOOST_AUTO_TEST_CASE(loginClientUsesBoundedUserAgent) {
    struct Sample {
        std::string text;
        std::string name;
        std::optional<ClientPlatform> platform;
    };
    const Sample samples[] = {
        { "Edg/1 Chrome/2 Windows Linux", "Edge", ClientPlatform::Windows },
        { "Android Linux EdgA/2 OPR/4", "Edge", ClientPlatform::Android },
        { "EdgiOS/1 iPhone Macintosh", "Edge", ClientPlatform::Ios },
        { "OPR/1 Chrome/2 Linux", "Opera", ClientPlatform::Linux },
        { "Chrome/3 Version/1 Safari/1", "Chrome", {} },
        { "CriOS/1 iPod", "Chrome", ClientPlatform::Ios },
        { "Firefox/1 Macintosh", "Firefox", ClientPlatform::Macos },
        { "FxiOS/1 iPad", "Firefox", ClientPlatform::Ios },
        { "Version/2 Safari/1", "Safari", {} },
        { "Safari/1 Linux", "", ClientPlatform::Linux },
        { std::string(505, 'x') + "Chrome/", "Chrome", {} },
        { std::string(506, 'x') + "Chrome/", "", {} },
        { "unknown", "", {} }
    };
    for (const auto& sample : samples) {
        HttpHeaders headers;
        headers.append("User-Agent", sample.text);
        auto client = loginClient(headers);
        BOOST_CHECK_EQUAL(client.name ? client.name->value() : "", sample.name);
        BOOST_CHECK(client.platform == sample.platform);
    }
    HttpHeaders headers;
    auto missing = loginClient(headers);
    BOOST_CHECK(!missing.name && !missing.platform);
    headers.append("User-Agent", "Chrome/1 Linux");
    headers.append("User-Agent", "Firefox/2 Windows");
    auto ambiguous = loginClient(headers);
    BOOST_CHECK(!ambiguous.name && !ambiguous.platform);
    auto input = loginBody();
    input["client_name"] = "  桌面  ";
    auto parsed = parseLoginJson(input.dump(), source(), ambiguous);
    BOOST_REQUIRE(std::holds_alternative<LoginCommand>(parsed));
    const auto& client = std::get<LoginCommand>(parsed).client;
    BOOST_REQUIRE(client.name);
    BOOST_CHECK_EQUAL(client.name->value(), "  桌面  ");
    BOOST_CHECK(!client.platform);
}

// 显式名称按 UTF-8 字节计长，不能从请求体提交来源地址或平台。
BOOST_AUTO_TEST_CASE(explicitClientNameRejectsAmbiguousOrOversizedValues) {
    auto input = loginBody();
    input["client_name"] = std::string(61, 'x') + "云";
    BOOST_CHECK(std::holds_alternative<LoginCommand>(parseLoginJson(input.dump(), source())));
    for (const auto& value : { Json(nullptr), Json(""), Json(1), Json("a\nb"), Json(std::string(62, 'x') + "云") }) {
        input["client_name"] = value;
        invalid(parseLoginJson(input.dump(), source()));
    }
    input["client_name"] = "Desktop";
    auto prefix = input.dump();
    prefix.pop_back();
    for (auto rest : { R"(,"client_\u006eame":"x"})", R"(,"source_ip":"192.0.2.1"})", R"(,"platform":"linux"})" })
        invalid(parseLoginJson(prefix + rest, source()));
}
