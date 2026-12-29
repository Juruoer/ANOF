#include <anof/application/maintenance/PrepareInstance.h>
#include <anof/infrastructure/config/TomlInstanceConfiguration.h>
#include <anof/infrastructure/config/internal/ConfigurationText.h>
#include <anof/infrastructure/system/internal/BoundedFileRead.h>
#include <anof/infrastructure/system/internal/InstanceFiles.h>

#include <cmath>
#include <cstdint>
#include <limits>
#include <new>
#include <string_view>
#include <toml++/toml.hpp>

namespace anof::infrastructure::config {
namespace {

/// 从持锁实例读取并解析启动配置。只在 load 期间借用租约，返回值独立于文件及解析树。
class TomlInstanceConfigurationLoader final : public InstanceConfigurationLoader {
    bool content_;

public:
    explicit TomlInstanceConfigurationLoader(bool content = false) : content_(content) {}
    Result<InstanceConfiguration> load(const InstanceLease& lease) override {
        try {
            auto directory = system::detail::instanceDirectory(lease);
            if (!directory) return directory.error();
            auto file = system::detail::openPrivateFile(directory.value(), "config.toml", false);
            if (!file) return file.error();
            auto text = system::detail::readBoundedFile(file.value().get(), 65536, ErrorCode::InvalidArgument);
            if (!text) return text.error();
            return detail::parseConfiguration(text.value(), false, content_);
        } catch (const toml::parse_error&) {
            // parser 诊断可能含凭据或整行配置，禁止传播或记录 what()。
            return ErrorCode::InvalidArgument;
        } catch (const std::bad_alloc&) {
            return ErrorCode::InternalError;
        }
    }
};
}  // namespace

/// 按规范绝对路径读取恢复配置，只有分享设置允许采用默认值。
static Result<InstanceConfiguration> loadExplicit(const std::filesystem::path& path, bool content) {
    if (!path.is_absolute() || path.lexically_normal() != path || path.filename().empty()) return ErrorCode::InvalidArgument;
    auto parent = system::detail::openControlledDirectory(path.parent_path());
    if (!parent) return parent.error();
    auto file = system::detail::openPrivateFile(parent.value().rootFd.get(), path.filename().c_str(), false);
    if (!file) return file.error();
    auto text = system::detail::readBoundedFile(file.value().get(), 65536, ErrorCode::InvalidArgument);
    if (!text) return text.error();
    return detail::parseRestoreConfiguration(text.value(), content);
}
Result<InstanceConfiguration> loadExplicitInstanceConfiguration(const std::filesystem::path& path) {
    return loadExplicit(path, false);
}
Result<InstanceConfiguration> loadExplicitContentConfiguration(const std::filesystem::path& path) {
    return loadExplicit(path, true);
}
Result<std::unique_ptr<InstanceConfigurationLoader>> makeTomlContentConfigurationLoader() {
    return std::unique_ptr<InstanceConfigurationLoader>(new TomlInstanceConfigurationLoader(true));
}

Result<std::unique_ptr<InstanceConfigurationLoader>> makeTomlInstanceConfigurationLoader() {
    try {
        return std::unique_ptr<InstanceConfigurationLoader>(new TomlInstanceConfigurationLoader);
    } catch (const std::bad_alloc&) {
        return ErrorCode::InternalError;
    }
}

}  // namespace anof::infrastructure::config
