#include <anof/application/maintenance/PrepareInstance.h>

#include <cmath>
#include <utility>

namespace anof {

Result<void> validateContentConfiguration(const ContentConfiguration& c, const std::filesystem::path& root) {
    if (c.format == ContentFormat::Plain) {
        if (!c.keyFile.empty()) return ErrorCode::InvalidArgument;
        return {};
    }
    const auto& path = c.keyFile;
    const auto& raw = path.native();
    if (c.format != ContentFormat::XChaCha20Poly1305V1 || !path.is_absolute() || !path.has_filename() ||
        raw.size() >= 4096 || raw != path.lexically_normal().native() || raw.find("//") != std::string::npos)
        return ErrorCode::InvalidArgument;
    for (unsigned char ch : raw)
        if (ch < 32 || ch == 127) return ErrorCode::InvalidArgument;
    if (!root.empty()) {
        auto relative = path.lexically_relative(root.lexically_normal());
        if (relative.empty() || *relative.begin() != "..") return ErrorCode::InvalidArgument;
    }
    return {};
}

Result<void> validateInstanceConfiguration(const InstanceConfiguration& configuration) {
    if (!validateContentConfiguration(configuration.content) || !configuration.uploads.time.valid() ||
        !configuration.sharing.valid())
        return ErrorCode::InvalidArgument;
    if (!isTrustedLoopbackProxy(configuration.listenAddress) ||
        configuration.metadataQueue == 0 || configuration.metadataQueue > 256 ||
        configuration.httpInFlight == 0 || configuration.httpInFlight > 128 ||
        !std::isfinite(configuration.shutdownGraceSeconds) || configuration.shutdownGraceSeconds < 0 ||
        configuration.shutdownGraceSeconds > 30) return ErrorCode::InvalidArgument;
    if (configuration.developmentHttp) {
        if (configuration.webEnabled || !configuration.publicOrigin.empty() || !configuration.trustedProxies.empty())
            return ErrorCode::InvalidArgument;
    } else {
        auto origin = PublicOrigin::parse(configuration.publicOrigin);
        if (!origin || origin.value().value() != configuration.publicOrigin || configuration.trustedProxies.empty() ||
            configuration.trustedProxies.size() > 2) return ErrorCode::InvalidArgument;
        for (const auto& proxy : configuration.trustedProxies)
            if (!isTrustedLoopbackProxy(proxy)) return ErrorCode::InvalidArgument;
        if (configuration.trustedProxies.size() == 2 && configuration.trustedProxies[0] == configuration.trustedProxies[1])
            return ErrorCode::InvalidArgument;
    }
    return {};
}

Result<PreparedInstance> prepareInstance(const std::filesystem::path& root, InstanceLockProvider& locks,
                                         InstanceConfigurationLoader& configuration, InstanceMaintenance& maintenance) {
    try {
        auto locked = locks.acquire(root);
        if (!locked) return locked.error();
        auto lease = std::move(locked).value();
        if (!lease || !lease->root().is_absolute()) return ErrorCode::IntegrityError;
        auto loaded = configuration.load(*lease);
        if (!loaded) return loaded.error();
        auto valid = validateInstanceConfiguration(loaded.value());
        if (!valid) return valid.error();
        if (!validateContentConfiguration(loaded.value().content, lease->root()) ||
            loaded.value().content.format != ContentFormat::Plain)
            return ErrorCode::IntegrityError;
        auto verified = maintenance.verify(*lease);
        if (!verified) return verified.error();
        return PreparedInstance{ std::move(lease), std::move(loaded).value() };
    } catch (...) {
        // 维护实现的异常不能绕过局部 lease 的 RAII 释放，也不回显文件内容。
        return ErrorCode::InternalError;
    }
}

}  // namespace anof
