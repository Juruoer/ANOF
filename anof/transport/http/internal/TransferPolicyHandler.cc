#include <anof/domain/transfer/TransferValues.h>
#include <anof/transport/http/IdentityStream.h>
#include <anof/transport/http/RequestCredentials.h>
#include <anof/transport/http/internal/AdminResourceHandler.h>
#include <anof/transport/http/internal/FlatJson.h>
#include <anof/transport/http/internal/JsonOutput.h>
#include <anof/transport/http/internal/TransferPolicyHandler.h>

#include <array>

namespace anof::http::internal {
namespace {
using namespace muduox::net;
using Json = nlohmann::json;
/// 解析标识并拒绝非规范拼写。
template <class Id>
Result<Id> canonicalId(std::string_view text) {
    auto id = Id::parse(text);
    if (!id || id.value().toString() != text) return ErrorCode::InvalidArgument;
    return id;
}
/// 同时校验标签分量的十进制形式与目标量的范围。
template <class Q>
Result<Q> number(std::string_view text) {
    auto n = parseTransferDecimal(text);
    if (!n) return n.error();
    return Q::from(n.value().value());
}
/// 读取单一强条件，按自身前缀恢复绑定，留待授权后比较。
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
    if ((field[0] == "uc" || field[0] == "dc") && count == 6) {
        auto user = canonicalId<UserId>(field[2]);
        auto revision = number<Revision>(field[3]);
        auto configured = number<TransferCount>(field[4]), maximum = number<TransferCount>(field[5]);
        if (!user || !revision || !configured || !maximum) return ProtocolError::InvalidArgument;
        if (field[0] == "dc")
            return TransferPolicyCondition{ DownloadConcurrencyTag{ instance.value(), user.value(), revision.value(),
                                                                    configured.value(), maximum.value() } };
        return TransferPolicyCondition{ UploadConcurrencyTag{ instance.value(), user.value(), revision.value(),
                                                              configured.value(), maximum.value() } };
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
/// 将显式空值解释为继承，数值零仍交由对应策略类型判定。
template <class Q>
Result<std::optional<Q>> setting(const Field& field) {
    if (field.isNull) return std::optional<Q>{};
    auto value = Q::from(field.integer);
    if (!value) return value.error();
    return std::optional<Q>{ value.value() };
}
/// 两个方向都必须出现，分别允许清除覆盖。
Parsed<TransferRateOverrides> ratesInput(std::string_view body) {
    FlatJson json{ { "upload_kib_s", FieldType::NullableInteger }, { "download_kib_s", FieldType::NullableInteger } };
    if (auto error = json.parse(body)) return *error;
    auto up = setting<TransferRate>(json[0]), down = setting<TransferRate>(json[1]);
    if (!up || !down) return ProtocolError::InvalidArgument;
    return TransferRateOverrides{ up.value(), down.value() };
}
/// 缺少覆盖时输出 null，保留显式零值。
template <class Q>
Json nullable(const std::optional<Q>& value) { return value ? Json(value->value()) : Json(nullptr); }
/// 将两个方向的实际速率输出为整数。
Json rates(TransferRates v) { return { { "upload_kib_s", v.upload.value() }, { "download_kib_s", v.download.value() } }; }
/// 分别保留两个方向是否继承的区别。
Json rates(const TransferRateOverrides& v) { return { { "upload_kib_s", nullable(v.upload) }, { "download_kib_s", nullable(v.download) } }; }
/// 生成默认策略与用户策略共同依赖的标签部分。
std::string rateSuffix(const RateDefaultsTag& tag) {
    return "." + std::to_string(tag.revision.value()) + "." + std::to_string(tag.configured.upload.value()) + "." +
           std::to_string(tag.configured.download.value());
}
/// 给成功表示添加带引号的强标签。
JsonResponse tagged(RequestId id, const Json& json, const std::string& tag) {
    auto out = jsonResponse(200, "OK", id, json);
    out.headers.addHeader("ETag", "\"" + tag + "\"");
    return out;
}
/// 输出本人登记计数和容量限制，计数与配置的编码类型不同。
Result<JsonResponse> representation(const UploadCapacityView& v, RequestId id) {
    return jsonResponse(200, "OK", id, { { "active_count", std::to_string(v.activeCount) }, { "record_count", std::to_string(v.recordCount) }, { "max_active_uploads_per_user", v.limits.activeUser.value() }, { "max_active_uploads_total", v.limits.activeInstance.value() }, { "max_upload_records_per_user", v.limits.recordsUser.value() }, { "max_upload_records_total", v.limits.recordsInstance.value() }, { "upload_idle_timeout_days", v.time.idle.value() }, { "upload_max_lifetime_days", v.time.lifetime.value() }, { "upload_history_retention_days", v.time.retention.value() } });
}
/// 组合账户覆盖与默认并发，标签同时绑定实例上限。
template <class View>
Result<JsonResponse> concurrencyResponse(const View& v, RequestId id, std::string prefix) {
    const auto& t = v.tag;
    return tagged(id,
                  { { "user_id", t.user.toString() },
                    { "default", t.configured.value() },
                    { "instance_max", t.instanceMax.value() },
                    { "override", nullable(v.overrideValue) },
                    { "effective", v.effective.value() } },
                  prefix + t.instance.toString() + "." + t.user.toString() + "." + std::to_string(t.revision.value()) +
                      "." + std::to_string(t.configured.value()) + "." + std::to_string(t.instanceMax.value()));
}
/// 输出上传并发表示及上传专用标签。
Result<JsonResponse> representation(const UploadConcurrencyView& v, RequestId id) {
    return concurrencyResponse(v, id, "uc.");
}
/// 输出下载并发表示及下载专用标签。
Result<JsonResponse> representation(const DownloadConcurrencyView& v, RequestId id) {
    return concurrencyResponse(v, id, "dc.");
}
/// 输出账户默认速率和配置依赖。
Result<JsonResponse> representation(const RateDefaultsView& v, RequestId id) {
    return tagged(id, defaultRatesJson(v), "rd." + v.tag.instance.toString() + rateSuffix(v.tag));
}
/// 用户速率标签同时绑定用户版本和默认策略。
Result<JsonResponse> representation(const UserRatesView& v, RequestId id) {
    const auto& t = v.tag;
    return tagged(id,
                  { { "user_id", t.user.toString() },
                    { "default", rates(v.defaults) },
                    { "override", rates(v.overrides) },
                    { "effective", rates(v.effective) } },
                  "ur." + t.defaults.instance.toString() + "." + t.user.toString() + "." +
                      std::to_string(t.revision.value()) + rateSuffix(t.defaults));
}
/// 将命令与匹配的表示重载绑定到同一次异步请求。
template <class C, class V, class Parser, class Dispatcher>
HttpRequestDecision stream(Dispatcher& dispatcher, RequestContext ctx, RequestBody kind, Parser parser, const std::function<bool()>& ready) {
    return HttpRequestDecision::streaming(makeIdentityStream<C, V>(
        dispatcher, ctx, kind, std::move(parser),
        [](const V& value, RequestId id) { return representation(value, id); }, ready));
}
/// 按并发方向构造设置命令，允许显式清除覆盖。
template <class Command, class View, class Dispatcher>
HttpRequestDecision setConcurrency(Dispatcher& dispatcher, RequestContext ctx, UserId user,
                                   TransferPolicyCondition expected, const std::function<bool()>& ready) {
    return stream<Command, View>(dispatcher, ctx, RequestBody::Json, [expected, user](auto body) -> Parsed<Command> {
        FlatJson json{{ "override", FieldType::NullableInteger }};
        if (auto error = json.parse(body)) return *error;
        auto value = setting<TransferCount>(json[0]);
        if (!value) return ProtocolError::InvalidArgument;
        return Command{ user, expected, value.value() }; }, ready);
}
}  // namespace

Json defaultRatesJson(const RateDefaultsView& v) {
    return { { "configured", rates(v.tag.configured) },
             { "override", rates(v.overrides) },
             { "effective", rates(v.effective) } };
}
std::optional<HttpRequestDecision> policyDecision(const HttpRequest& head, std::string_view pattern,
                                                  std::optional<std::string_view> rawUser, RequestContext ctx,
                                                  TransferPolicyDispatcher& dispatcher,
                                                  TransferCapacityDispatcher& capacity,
                                                  const std::function<bool()>& ready) {
    const bool defaults = pattern == "/api/v1/admin/transfer-rate-defaults";
    const bool concurrency = pattern == "/api/v1/users/me/upload-concurrency" || pattern == "/api/v1/admin/users/:user_id/upload-concurrency";
    const bool download = pattern == "/api/v1/users/me/download-concurrency" ||
                          pattern == "/api/v1/admin/users/:user_id/download-concurrency";
    const bool snapshot = pattern == "/api/v1/users/me/upload-capacity";
    if (!download && !snapshot && !defaults && !concurrency && pattern != "/api/v1/users/me/transfer-rates" &&
        pattern != "/api/v1/admin/users/:user_id/transfer-rates")
        return {};
    auto reject = [&](ProtocolError error) { return HttpRequestDecision::respond(errorResponse(error, ctx.requestId).buffered(true)); };
    if (auto e = validateNoQuery(head.query())) return reject(*e);
    std::optional<UserId> target;
    // 管理员操作自身账户也要保留显式目标，避免绕过管理员授权。
    if (pattern.find(":user_id") != pattern.npos) {
        if (!rawUser) return reject(ProtocolError::InternalError);
        auto id = canonicalId<UserId>(*rawUser);
        if (!id) return reject(ProtocolError::InvalidArgument);
        target = id.value();
    }
    if (head.method() == HttpRequest::kGet) {
        if (auto e = validateBodylessHeaders(head.headers())) return reject(*e);
        if (snapshot)
            return stream<GetMyUploadCapacity, UploadCapacityView>(
                capacity, ctx, RequestBody::None,
                [](auto) { return Parsed<GetMyUploadCapacity>{ GetMyUploadCapacity{} }; }, ready);
        if (download)
            return stream<GetDownloadConcurrency, DownloadConcurrencyView>(
                capacity, ctx, RequestBody::None,
                [target](auto) -> Parsed<GetDownloadConcurrency> { return GetDownloadConcurrency{ target }; }, ready);
        if (defaults)
            return stream<GetRateDefaults, RateDefaultsView>(
                dispatcher, ctx, RequestBody::None, [](auto) -> Parsed<GetRateDefaults> { return GetRateDefaults{}; },
                ready);
        if (concurrency)
            return stream<GetUploadConcurrency, UploadConcurrencyView>(
                dispatcher, ctx, RequestBody::None,
                [target](auto) -> Parsed<GetUploadConcurrency> { return GetUploadConcurrency{ target }; }, ready);
        return stream<GetUserRates, UserRatesView>(
            dispatcher, ctx, RequestBody::None,
            [target](auto) -> Parsed<GetUserRates> { return GetUserRates{ target }; }, ready);
    }
    if (auto e = validateJsonContentHeaders(head.headers())) return reject(*e);
    auto tag = condition(head.headers());
    if (auto e = std::get_if<ProtocolError>(&tag)) return reject(*e);
    auto expected = std::get<TransferPolicyCondition>(tag);
    if (download) return setConcurrency<SetDownloadConcurrency, DownloadConcurrencyView>(capacity, ctx, *target, expected, ready);
    if (concurrency) return setConcurrency<SetUploadConcurrency, UploadConcurrencyView>(dispatcher, ctx, *target, expected, ready);
    if (defaults)
        return stream<SetRateDefaults, RateDefaultsView>(
            dispatcher, ctx, RequestBody::Json,
            [expected](auto body) -> Parsed<SetRateDefaults> {
                auto v = ratesInput(body);
                if (auto e = std::get_if<ProtocolError>(&v)) return *e;
                return SetRateDefaults{ expected, std::get<TransferRateOverrides>(v) };
            },
            ready);
    return stream<SetUserRates, UserRatesView>(
        dispatcher, ctx, RequestBody::Json,
        [expected, user = *target](auto body) -> Parsed<SetUserRates> {
            auto v = ratesInput(body);
            if (auto e = std::get_if<ProtocolError>(&v)) return *e;
            return SetUserRates{ user, expected, std::get<TransferRateOverrides>(v) };
        },
        ready);
}
}  // namespace anof::http::internal
