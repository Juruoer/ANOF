// 提供以独占租约保护实例的 Linux 锁入口。

#pragma once

#include <anof/application/ports/InstancePreparation.h>

#include <memory>

namespace anof::infrastructure::system {

/// 创建 Linux 实例独占锁提供者。工厂不访问实例路径，构造失败返回 InternalError。
/// acquire 只接纳已有绝对实例根，成功返回持有目录及锁描述符的非空 lease。
/// 非阻塞锁竞争为 Conflict；lease 析构释放，不删除或替换锁文件。
Result<std::unique_ptr<InstanceLockProvider>> makeLinuxInstanceLockProvider();

}  // namespace anof::infrastructure::system
