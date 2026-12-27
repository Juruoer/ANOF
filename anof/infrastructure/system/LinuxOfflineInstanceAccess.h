// 提供离线检查与目标目录互斥访问的构造入口。

#pragma once
#include <anof/application/ports/ContentStore.h>
#include <anof/application/ports/OfflineInstanceAccess.h>
namespace anof::infrastructure::system {
/// 创建支持持锁检查和副本捕获的离线访问器。明文实例也须提供内容保护对象，并保持到访问器销毁。
Result<std::unique_ptr<OfflineInstanceAccess>> makeLinuxOfflineInstanceAccess(const ContentProtection&);
/// 构造未绑定的访问器，获取锁和捕获操作均报告格式不支持。
Result<std::unique_ptr<OfflineInstanceAccess>> makeLinuxOfflineInstanceAccess();
}  // namespace anof::infrastructure::system
