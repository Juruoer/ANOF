#pragma once

#include <anof/application/ports/InstanceInitialization.h>

#include <memory>

namespace anof::infrastructure::system {

// 构造不访问实例。工厂失败归于 Validate，实际操作报告各自阶段。
InitResult<std::unique_ptr<InstanceInitializer>> makeLinuxInstanceInitializer();
// 无配置工厂仅用于 openPending(root)，从持锁实例读取并验证配置。
InitResult<std::unique_ptr<InstanceInitializer>> makeLinuxContentInitializer();
InitResult<std::unique_ptr<InstanceInitializer>> makeLinuxContentInitializer(const InstanceConfiguration&);

}  // namespace anof::infrastructure::system
