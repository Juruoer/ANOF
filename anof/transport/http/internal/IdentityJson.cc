#include <anof/transport/http/JsonResponse.h>
#include <anof/transport/http/internal/IdentityJson.h>
#include <arpa/inet.h>

#include <algorithm>

namespace anof::http::internal {
using Json = nlohmann::json;
Result<Json> originJson(const std::optional<LoginOrigin>& origin) {
    Json fields{ { "source_ip", nullptr }, { "client_name", nullptr }, { "platform", nullptr } };
    if (!origin) return fields;
    const auto& bytes = origin->source.bytes();
    const bool mapped = std::all_of(bytes.begin(), bytes.begin() + 10, [](auto b) { return !b; }) &&
                        bytes[10] == 255 && bytes[11] == 255;
    char ip[INET6_ADDRSTRLEN];
    if (!inet_ntop(mapped ? AF_INET : AF_INET6, bytes.data() + (mapped ? 12 : 0), ip, sizeof(ip)))
        return ErrorCode::InternalError;
    fields["source_ip"] = ip;
    if (origin->client.name) fields["client_name"] = origin->client.name->value();
    if (origin->client.platform) {
        const char* name = nullptr;
        switch (*origin->client.platform) {
        case ClientPlatform::Android:
            name = "android";
            break;
        case ClientPlatform::Ios:
            name = "ios";
            break;
        case ClientPlatform::Windows:
            name = "windows";
            break;
        case ClientPlatform::Macos:
            name = "macos";
            break;
        case ClientPlatform::Linux:
            name = "linux";
            break;
        }
        if (!name) return ErrorCode::InternalError;
        fields["platform"] = name;
    }
    return fields;
}
std::string userTag(const UserProfile& user) {
    return "\"user-" + user.id.toString() + "-" + std::to_string(user.revision.value()) + "\"";
}
Result<Json> userJson(const UserProfile& user) {
    auto created = formatUtcTimestamp(user.createdAt);
    auto updated = formatUtcTimestamp(user.updatedAt);
    if (!created || !updated || !LoginName::parse(user.login.value()) || !DisplayName::parse(user.displayName.value()))
        return ErrorCode::InternalError;
    const char* role = nullptr;
    switch (user.role) {
    case UserRole::Member:
        role = "member";
        break;
    case UserRole::Administrator:
        role = "administrator";
        break;
    }
    if (!role) return ErrorCode::InternalError;
    return Json{ { "id", user.id.toString() },
                 { "login", user.login.value() },
                 { "display_name", user.displayName.value() },
                 { "role", role },
                 { "enabled", user.enabled },
                 { "revision", std::to_string(user.revision.value()) },
                 { "created_at", created.value() },
                 { "updated_at", updated.value() } };
}
/// 将两种计量转为字符串以保留整数精度。
Json amountJson(const QuotaDelta& amount) {
    return { { "bytes", std::to_string(amount.bytes.value()) }, { "nodes", std::to_string(amount.nodes.value()) } };
}
Json quotaJson(const QuotaSnapshot& quota) {
    return { { "limit", amountJson(quota.state.limit) },
             { "used", amountJson(quota.state.used) },
             { "reserved", amountJson(quota.state.reserved) },
             { "revision", std::to_string(quota.revision.value()) } };
}
}  // namespace anof::http::internal
