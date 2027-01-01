// 会话和审计共享相同的地址、名称、平台编码。
#pragma once
#include <anof/domain/identity/LoginOrigin.h>
#include <anof/infrastructure/persistence/sqlite/SqliteIdentitySql.h>

#include <algorithm>

namespace anof::infrastructure::sqlite::detail {
/// 按连续三列解码登录来源，保留未知名称和平台的空值。
inline Result<LoginOrigin> readOrigin(const SqliteStatement& s, int column) {
    auto ip = s.blob(column);
    auto name = s.isNull(column + 1), platform = s.isNull(column + 2);
    if (!ip || ip.value().size() != 16 || !name || !platform) return ErrorCode::IntegrityError;
    std::array<std::uint8_t, 16> bytes{};
    std::copy(ip.value().begin(), ip.value().end(), bytes.begin());
    LoginOrigin origin{ AuthenticationSource::ipv6(bytes), {} };
    if (!name.value()) {
        auto text = s.boundedTextView(column + 1, 64);
        if (!text) return ErrorCode::IntegrityError;
        auto client = ClientName::parse(text.value());
        if (!client) return ErrorCode::IntegrityError;
        origin.client.name = std::move(client).value();
    }
    if (!platform.value()) {
        auto value = s.integer(column + 2);
        if (!value || value.value() < 0 || value.value() > 4) return ErrorCode::IntegrityError;
        origin.client.platform = static_cast<ClientPlatform>(value.value());
    }
    return origin;
}
/// 参数借用来源对象到语句绑定完成。
inline Parameter address(const LoginOrigin& origin) { return BlobParameter{ origin.source.bytes().data(), 16 }; }
inline Parameter clientName(const LoginOrigin& origin) { return origin.client.name ? Parameter(origin.client.name->value()) : Parameter(nullptr); }
inline Parameter platform(const LoginOrigin& origin) { return origin.client.platform ? Parameter(static_cast<std::int64_t>(*origin.client.platform)) : Parameter(nullptr); }
}  // namespace anof::infrastructure::sqlite::detail
