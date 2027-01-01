// 提供持锁启动和显式恢复两种 TOML 配置读取入口。

#pragma once

#include <anof/application/ports/InstancePreparation.h>

#include <memory>

namespace anof::infrastructure::config {

/// 构造启动加载器，要求显式指定内容模式，其余可选项按默认值解析。
Result<std::unique_ptr<InstanceConfigurationLoader>> makeTomlContentConfigurationLoader();
/// 从受控路径加载含内容表的恢复配置，分享和会话设置可选，不访问实例锁。
Result<InstanceConfiguration> loadExplicitContentConfiguration(const std::filesystem::path&);

/// 从显式路径读取恢复配置，检查目录和文件权限，不写回默认值。
Result<InstanceConfiguration> loadExplicitInstanceConfiguration(const std::filesystem::path&);

/// 创建从持锁实例读取配置的加载器。工厂不读文件，构造失败返回 InternalError。
/// load 仅接受 Linux 实例锁提供者的活动 lease，经目录描述符读取固定配置。
/// 不保留 lease 引用；返回自有值，非法配置为 InvalidArgument。
Result<std::unique_ptr<InstanceConfigurationLoader>> makeTomlInstanceConfigurationLoader();

}  // namespace anof::infrastructure::config
