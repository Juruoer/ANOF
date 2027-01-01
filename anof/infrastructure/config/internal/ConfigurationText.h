// 约定启动、初始化和恢复共用的配置文本与值比较方式。

#pragma once
#include <anof/application/ports/InstancePreparation.h>

#include <string_view>

namespace anof::infrastructure::config::detail {
/// 将 TOML 文本解析为通过实例校验的配置。requireComplete 要求全部字段，content 要求显式内容表。
Result<InstanceConfiguration> parseConfiguration(std::string_view text, bool requireComplete = false, bool content = false);
/// 显式恢复输入允许省略分享和会话设置，其余必填字段与封存配置相同。
Result<InstanceConfiguration> parseRestoreConfiguration(std::string_view text, bool content);
/// 输出可供严格模式重新读取的配置，包含默认值。
Result<std::string> serializeConfiguration(const InstanceConfiguration&);
/// 按字段比较重新加载的配置，不依赖序列化顺序或文本写法。
bool sameConfiguration(const InstanceConfiguration&, const InstanceConfiguration&);
}  // namespace anof::infrastructure::config::detail
