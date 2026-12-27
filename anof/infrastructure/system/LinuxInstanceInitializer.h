// 提供创建新实例和接续已有初始化的 Linux 工厂。

#pragma once

#include <anof/application/ports/InstanceInitialization.h>

#include <memory>

namespace anof::infrastructure::system {

/// 用默认配置创建 Linux 实例初始化器。构造不访问实例，工厂失败归入 Validate 阶段。
InitResult<std::unique_ptr<InstanceInitializer>> makeLinuxInstanceInitializer();
/// 创建仅用于续作的初始化器。调用 openPending(root) 时从持锁实例读取并验证配置。
InitResult<std::unique_ptr<InstanceInitializer>> makeLinuxContentInitializer();
/// 为新建实例构造初始化器。工厂校验并复制配置，创建时另核对内容密钥与实例绑定。
InitResult<std::unique_ptr<InstanceInitializer>> makeLinuxContentInitializer(const InstanceConfiguration&);

}  // namespace anof::infrastructure::system
