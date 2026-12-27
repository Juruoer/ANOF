#include <anof/transport/http/AccountRequest.h>
#include <anof/transport/http/internal/FlatJson.h>

#include <charconv>

namespace anof::http {
namespace {
/// 将规范十进制文本解析为非负整数。符号、空白、多余前导零或溢出均返回空选项。
std::optional<std::int64_t> decimal(std::string_view text) {
    if (text.empty() || (text.size() > 1 && text.front() == '0') ||
        text.find_first_not_of("0123456789") != std::string_view::npos)
        return std::nullopt;
    std::int64_t value = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    if (result.ec != std::errc{} || result.ptr != text.data() + text.size()) return std::nullopt;
    return value;
}
/// 消费一个规范 ID 及其分隔符，失败时保留原视图。
template <typename IdType>
std::optional<IdType> takeId(std::string_view& text) {
    if (text.size() < 37 || text[36] != '-') return std::nullopt;
    const auto raw = text.substr(0, 36);
    const auto id = IdType::parse(raw);
    if (!id || id.value().toString() != raw) return std::nullopt;
    text.remove_prefix(37);
    return id.value();
}
/// 按请求类型提取一组额度或注册默认的两组额度。
/// 单项模式把 limit 保存到 first，默认模式把 private 和 contribution 分别保存到对应结果。
/// 每份正文使用独立解析器，只有 parse 成功后才能读取结果。
class QuotaJson final : public nlohmann::json_sax<nlohmann::json> {
public:
    explicit QuotaJson(bool defaults) : defaults_(defaults) {}
    std::optional<QuotaDelta> first;
    std::optional<QuotaDelta> contribution;
    /// 解析一份额度正文，检查所选模式要求的所有额度是否齐全。
    bool parse(std::string_view body) {
        return body.find('\0') == body.npos && nlohmann::json::sax_parse(body.begin(), body.end(), this) && first &&
               (!defaults_ || contribution);
    }
    bool null() override { return false; }
    bool boolean(bool) override { return false; }
    bool number_integer(number_integer_t) override { return false; }
    bool number_unsigned(number_unsigned_t) override { return false; }
    bool number_float(number_float_t, const string_t&) override { return false; }
    bool binary(binary_t&) override { return false; }
    bool start_array(std::size_t) override { return false; }
    bool end_array() override { return false; }
    bool parse_error(std::size_t, const std::string&, const nlohmann::detail::exception&) override { return false; }
    bool start_object(std::size_t) override {
        if (depth_ >= 2 || (depth_ == 1 && !group_)) return false;
        ++depth_;
        return true;
    }
    bool key(string_t& key) override {
        // 键已经解码，转义拼写不能绕过同组字段的重复检查。
        if (depth_ == 1) {
            if (key == (defaults_ ? "private" : "limit") && !first)
                group_ = &first;
            else if (defaults_ && key == "contribution" && !contribution)
                group_ = &contribution;
            else
                return false;
        } else if (key == "bytes" && !bytes_) {
            field_ = &bytes_;
        } else if (key == "nodes" && !nodes_) {
            field_ = &nodes_;
        } else {
            return false;
        }
        return true;
    }
    bool string(string_t& value) override {
        if (!field_) return false;
        *field_ = decimal(value);
        return field_->has_value();
    }
    bool end_object() override {
        if (--depth_ == 0) return true;
        if (!bytes_ || !nodes_) return false;
        // 一组完整后才写入目标，清空临时值以免下一组从前一组补齐缺项。
        *group_ = QuotaDelta{ ByteCount::from(*bytes_).value(), NodeCount::from(*nodes_).value() };
        bytes_.reset();
        nodes_.reset();
        field_ = nullptr;
        group_ = nullptr;
        return true;
    }

private:
    bool defaults_;
    unsigned depth_ = 0;
    std::optional<QuotaDelta>* group_ = nullptr;
    std::optional<std::int64_t> bytes_, nodes_;
    std::optional<std::int64_t>* field_ = nullptr;
};

/// 取唯一条件并剥去外侧空白。
/// 返回值借用请求头，具体资源语法由调用者验证。
Parsed<std::string_view> strongCondition(const muduox::net::HttpHeaders& headers) {
    using Status = muduox::net::HttpHeaders::SingleStatus;
    const auto header = headers.getSingle("if-match");
    if (header.status == Status::Missing) return ProtocolError::PreconditionRequired;
    if (header.status != Status::Unique) return ProtocolError::InvalidArgument;
    auto tag = header.value;
    while (!tag.empty() && (tag.front() == ' ' || tag.front() == '\t')) tag.remove_prefix(1);
    while (!tag.empty() && (tag.back() == ' ' || tag.back() == '\t')) tag.remove_suffix(1);
    return tag;
}
}  // namespace

Parsed<AccountCondition> parseAccountCondition(const muduox::net::HttpHeaders& headers) {
    const auto tag = strongCondition(headers);
    if (auto error = std::get_if<ProtocolError>(&tag)) return *error;
    return parseAccountTag(std::get<std::string_view>(tag));
}
Parsed<QuotaDefaultsTag> parseQuotaDefaultsCondition(const muduox::net::HttpHeaders& headers) {
    const auto tag = strongCondition(headers);
    if (auto error = std::get_if<ProtocolError>(&tag)) return *error;
    auto text = std::get<std::string_view>(tag);
    if (text.substr(0, 4) != "\"qd." || text.back() != '"') return ProtocolError::InvalidArgument;
    text.remove_prefix(4);
    text.remove_suffix(1);
    const auto dot = text.find('.');
    if (dot == text.npos) return ProtocolError::InvalidArgument;
    const auto raw = text.substr(0, dot);
    const auto instance = InstanceId::parse(raw);
    const auto revision = decimal(text.substr(dot + 1));
    if (!instance || instance.value().toString() != raw || !revision || !*revision) return ProtocolError::InvalidArgument;
    return QuotaDefaultsTag{ instance.value(), Revision::from(*revision).value() };
}
Parsed<SetQuotaDefaults> parseQuotaDefaultsJson(std::string_view body, QuotaDefaultsTag expected) {
    if (body.size() > kMaxJsonBytes) return ProtocolError::RequestTooLarge;
    QuotaJson json(true);
    if (!json.parse(body)) return ProtocolError::InvalidArgument;
    auto value = QuotaDefaults::from(*json.first, *json.contribution);
    if (!value) return ProtocolError::InvalidArgument;
    return SetQuotaDefaults{ expected, value.value() };
}
Parsed<AccountCondition> parseAccountTag(std::string_view tag) {
    if (tag.size() < 2 || tag.front() != '"' || tag.back() != '"') return ProtocolError::InvalidArgument;
    tag.remove_prefix(1);
    tag.remove_suffix(1);
    if (tag.substr(0, 5) == "user-") {
        tag.remove_prefix(5);
        const auto id = takeId<UserId>(tag);
        const auto revision = decimal(tag);
        if (!id || !revision || *revision == 0) return ProtocolError::InvalidArgument;
        return AccountCondition{ UserCondition{ *id, Revision::from(*revision).value() } };
    }
    const bool contribution = tag.substr(0, 19) == "quota-contribution-";
    if (!contribution && tag.substr(0, 12) != "quota-space-") return ProtocolError::InvalidArgument;
    tag.remove_prefix(contribution ? 19 : 12);
    const auto space = takeId<SpaceId>(tag);
    if (!space) return ProtocolError::InvalidArgument;
    QuotaScope scope = SpaceQuota{ *space };
    if (contribution) {
        const auto user = takeId<UserId>(tag);
        if (!user) return ProtocolError::InvalidArgument;
        scope = PublicContributionQuota{ *space, *user };
    }
    const auto revision = decimal(tag);
    if (!revision || *revision == 0) return ProtocolError::InvalidArgument;
    return AccountCondition{ QuotaCondition{ scope, Revision::from(*revision).value() } };
}
Parsed<GetUserCommand> parseGetUser(std::string_view id) {
    const auto user = UserId::parse(id);
    if (!user) return ProtocolError::InvalidArgument;
    return GetUserCommand{ user.value() };
}
Parsed<QuotaScope> parseQuotaScope(std::string_view spaceId, std::optional<std::string_view> userId) {
    const auto space = SpaceId::parse(spaceId);
    if (!space) return ProtocolError::InvalidArgument;
    if (!userId) return QuotaScope{ SpaceQuota{ space.value() } };
    const auto user = UserId::parse(*userId);
    if (!user) return ProtocolError::InvalidArgument;
    return QuotaScope{ PublicContributionQuota{ space.value(), user.value() } };
}
Parsed<UpdateDisplayNameCommand> parseUpdateDisplayNameJson(std::string_view body, AccountCondition expected) {
    internal::FlatJson json{ { "display_name" } };
    if (const auto error = json.parse(body)) return *error;
    auto name = DisplayName::parse(json[0].text);
    if (!name) return ProtocolError::InvalidArgument;
    return UpdateDisplayNameCommand{ std::move(expected), std::move(name).value() };
}
Parsed<ChangePasswordCommand> parseChangePasswordJson(std::string_view body, AccountCondition expected, AuthenticationSource source) {
    internal::FlatJson json{ { "current_password" }, { "new_password" } };
    if (const auto error = json.parse(body)) return *error;
    auto current = PasswordInput::parse(json[0].text);
    auto next = PasswordInput::parse(json[1].text);
    if (!current || !next) return ProtocolError::InvalidArgument;
    return ChangePasswordCommand{ std::move(expected), std::move(current).value(), std::move(next).value(), source };
}
Parsed<SetUserEnabledCommand> parseSetUserEnabledJson(std::string_view body, UserId id, AccountCondition expected) {
    internal::FlatJson json{ { "enabled", internal::FieldType::Boolean } };
    if (const auto error = json.parse(body)) return *error;
    return SetUserEnabledCommand{ id, std::move(expected), json[0].boolean };
}
Parsed<SetQuotaLimitCommand> parseSetQuotaLimitJson(std::string_view body, QuotaScope scope, AccountCondition expected) {
    if (body.size() > kMaxJsonBytes) return ProtocolError::RequestTooLarge;
    QuotaJson json(false);
    if (!json.parse(body)) return ProtocolError::InvalidArgument;
    return SetQuotaLimitCommand{ std::move(scope), std::move(expected), *json.first };
}
}  // namespace anof::http
