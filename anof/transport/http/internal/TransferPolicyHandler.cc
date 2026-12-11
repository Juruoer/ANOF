#include <anof/domain/transfer/TransferValues.h>
#include <anof/transport/http/IdentityStream.h>
#include <anof/transport/http/RequestCredentials.h>
#include <anof/transport/http/internal/FlatJson.h>
#include <anof/transport/http/internal/JsonOutput.h>
#include <anof/transport/http/internal/TransferPolicyHandler.h>

#include <array>

namespace anof::http::internal {
namespace {
using namespace muduox::net;
using Json = nlohmann::json;
template <class Id>
Result<Id> canonicalId(std::string_view text) {
    auto id = Id::parse(text);
    if (!id || id.value().toString() != text) return ErrorCode::InvalidArgument;
    return id;
}
template <class Q>
Result<Q> number(std::string_view text) {
    auto n = parseTransferDecimal(text);
    if (!n) return n.error();
    return Q::from(n.value().value());
}
Parsed<TransferPolicyCondition> condition(const HttpHeaders& headers) {
    auto header = headers.getSingle("If-Match");
    using Status = HttpHeaders::SingleStatus;
    if (header.status == Status::Missing) return ProtocolError::PreconditionRequired;
    if (header.status != Status::Unique) return ProtocolError::InvalidArgument;
    auto text = header.value;
    const auto first = text.find_first_not_of(" \t");
    if (first == text.npos) return ProtocolError::InvalidArgument;
    text = text.substr(first, text.find_last_not_of(" \t") - first + 1);
    if (text.size() < 2 || text.front() != '"' || text.back() != '"') return ProtocolError::InvalidArgument;
    text.remove_prefix(1);
    text.remove_suffix(1);
    std::array<std::string_view, 7> field{};
    std::size_t count = 0;
    for (;;) {
        if (count == field.size()) return ProtocolError::InvalidArgument;
        auto dot = text.find('.');
        field[count++] = text.substr(0, dot);
        if (dot == text.npos) break;
        text.remove_prefix(dot + 1);
    }
    auto instance = canonicalId<InstanceId>(field[1]);
    if (!instance) return ProtocolError::InvalidArgument;
    if (field[0] == "uc" && count == 6) {
        auto user = canonicalId<UserId>(field[2]);
        auto revision = number<Revision>(field[3]);
        auto configured = number<TransferCount>(field[4]), maximum = number<TransferCount>(field[5]);
        if (user && revision && configured && maximum)
            return TransferPolicyCondition{ UploadConcurrencyTag{ instance.value(), user.value(), revision.value(), configured.value(), maximum.value() } };
    }
    const bool defaults = field[0] == "rd" && count == 5;
    if (!defaults && !(field[0] == "ur" && count == 7)) return ProtocolError::InvalidArgument;
    auto revision = number<Revision>(field[count - 3]);
    auto up = number<TransferRate>(field[count - 2]), down = number<TransferRate>(field[count - 1]);
    if (!revision || !up || !down) return ProtocolError::InvalidArgument;
    RateDefaultsTag base{ instance.value(), revision.value(), { up.value(), down.value() } };
    if (defaults) return TransferPolicyCondition{ base };
    auto user = canonicalId<UserId>(field[2]);
    auto userRev = number<Revision>(field[3]);
    if (!user || !userRev) return ProtocolError::InvalidArgument;
    return TransferPolicyCondition{ UserRatesTag{ base, user.value(), userRev.value() } };
}
template <class Q>
Result<std::optional<Q>> setting(const Field& field) {
    if (field.isNull) return std::optional<Q>{};
    auto value = Q::from(field.integer);
    if (!value) return value.error();
    return std::optional<Q>{ value.value() };
}
Parsed<TransferRateOverrides> ratesInput(std::string_view body) {
    FlatJson json{ { "upload_kib_s", FieldType::NullableInteger }, { "download_kib_s", FieldType::NullableInteger } };
    if (auto error = json.parse(body)) return *error;
    auto up = setting<TransferRate>(json[0]), down = setting<TransferRate>(json[1]);
    if (!up || !down) return ProtocolError::InvalidArgument;
    return TransferRateOverrides{ up.value(), down.value() };
}
template <class Q>
Json nullable(const std::optional<Q>& value) { return value ? Json(value->value()) : Json(nullptr); }
Json rates(TransferRates v) { return { { "upload_kib_s", v.upload.value() }, { "download_kib_s", v.download.value() } }; }
Json rates(const TransferRateOverrides& v) { return { { "upload_kib_s", nullable(v.upload) }, { "download_kib_s", nullable(v.download) } }; }
std::string rateSuffix(const RateDefaultsTag& tag) {
    return "." + std::to_string(tag.revision.value()) + "." + std::to_string(tag.configured.upload.value()) + "." + std::to_string(tag.configured.download.value());
}
JsonResponse tagged(RequestId id, const Json& json, const std::string& tag) {
    auto out = jsonResponse(200, "OK", id, json);
    out.headers.addHeader("ETag", "\"" + tag + "\"");
    return out;
}
Result<JsonResponse> representation(const UploadConcurrencyView& v, RequestId id) {
    const auto& t = v.tag;
    return tagged(id, { { "user_id", t.user.toString() }, { "default", t.configured.value() }, { "instance_max", t.instanceMax.value() }, { "override", nullable(v.overrideValue) }, { "effective", v.effective.value() } },
                  "uc." + t.instance.toString() + "." + t.user.toString() + "." + std::to_string(t.revision.value()) + "." + std::to_string(t.configured.value()) + "." + std::to_string(t.instanceMax.value()));
}
Result<JsonResponse> representation(const RateDefaultsView& v, RequestId id) {
    return tagged(id, { { "configured", rates(v.tag.configured) }, { "override", rates(v.overrides) }, { "effective", rates(v.effective) } }, "rd." + v.tag.instance.toString() + rateSuffix(v.tag));
}
Result<JsonResponse> representation(const UserRatesView& v, RequestId id) {
    const auto& t = v.tag;
    return tagged(id, { { "user_id", t.user.toString() }, { "default", rates(v.defaults) }, { "override", rates(v.overrides) }, { "effective", rates(v.effective) } },
                  "ur." + t.defaults.instance.toString() + "." + t.user.toString() + "." + std::to_string(t.revision.value()) + rateSuffix(t.defaults));
}
template <class C, class V, class Parser>
HttpRequestDecision stream(TransferPolicyDispatcher& dispatcher, RequestContext ctx, RequestBody kind, Parser parser, const std::function<bool()>& ready) {
    return HttpRequestDecision::streaming(makeIdentityStream<C, V>(dispatcher, ctx, kind, std::move(parser), [](const V& value, RequestId id) { return representation(value, id); }, ready));
}
}  // namespace

std::optional<HttpRequestDecision> policyDecision(const HttpRequest& head, std::string_view pattern, std::optional<std::string_view> rawUser,
                                                  RequestContext ctx, TransferPolicyDispatcher& dispatcher, const std::function<bool()>& ready) {
    const bool defaults = pattern == "/api/v1/admin/transfer-rate-defaults";
    const bool concurrency = pattern == "/api/v1/users/me/upload-concurrency" || pattern == "/api/v1/admin/users/:user_id/upload-concurrency";
    if (!defaults && !concurrency && pattern != "/api/v1/users/me/transfer-rates" && pattern != "/api/v1/admin/users/:user_id/transfer-rates") return {};
    auto reject = [&](ProtocolError error) { return HttpRequestDecision::respond(errorResponse(error, ctx.requestId).buffered(true)); };
    if (auto e = validateNoQuery(head.query())) return reject(*e);
    std::optional<UserId> target;
    if (pattern.find(":user_id") != pattern.npos) {
        if (!rawUser) return reject(ProtocolError::InternalError);
        auto id = canonicalId<UserId>(*rawUser);
        if (!id) return reject(ProtocolError::InvalidArgument);
        target = id.value();
    }
    if (head.method() == HttpRequest::kGet) {
        if (auto e = validateBodylessHeaders(head.headers())) return reject(*e);
        if (defaults) return stream<GetRateDefaults, RateDefaultsView>(dispatcher, ctx, RequestBody::None, [](auto) -> Parsed<GetRateDefaults> { return GetRateDefaults{}; }, ready);
        if (concurrency) return stream<GetUploadConcurrency, UploadConcurrencyView>(dispatcher, ctx, RequestBody::None, [target](auto) -> Parsed<GetUploadConcurrency> { return GetUploadConcurrency{ target }; }, ready);
        return stream<GetUserRates, UserRatesView>(dispatcher, ctx, RequestBody::None, [target](auto) -> Parsed<GetUserRates> { return GetUserRates{ target }; }, ready);
    }
    if (auto e = validateJsonContentHeaders(head.headers())) return reject(*e);
    auto tag = condition(head.headers());
    if (auto e = std::get_if<ProtocolError>(&tag)) return reject(*e);
    auto expected = std::get<TransferPolicyCondition>(tag);
    if (concurrency) return stream<SetUploadConcurrency, UploadConcurrencyView>(dispatcher, ctx, RequestBody::Json, [expected, user = *target](auto body) -> Parsed<SetUploadConcurrency> {
        FlatJson json{{"override",FieldType::NullableInteger}};
        if (auto e=json.parse(body)) return *e;
        auto v=setting<TransferCount>(json[0]);
        if (!v) return ProtocolError::InvalidArgument;
        return SetUploadConcurrency{user,expected,v.value()}; }, ready);
    if (defaults) return stream<SetRateDefaults, RateDefaultsView>(dispatcher, ctx, RequestBody::Json, [expected](auto body) -> Parsed<SetRateDefaults> {
        auto v=ratesInput(body);
        if (auto e=std::get_if<ProtocolError>(&v)) return *e;
        return SetRateDefaults{expected,std::get<TransferRateOverrides>(v)}; }, ready);
    return stream<SetUserRates, UserRatesView>(dispatcher, ctx, RequestBody::Json, [expected, user = *target](auto body) -> Parsed<SetUserRates> {
        auto v=ratesInput(body);
        if (auto e=std::get_if<ProtocolError>(&v)) return *e;
        return SetUserRates{user,expected,std::get<TransferRateOverrides>(v)}; }, ready);
}
}  // namespace anof::http::internal
