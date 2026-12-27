// 为初始化故障测试定义引导事务内的观察时点。

#pragma once
#include <anof/infrastructure/persistence/sqlite/SqliteConnection.h>
#include <anof/infrastructure/persistence/sqlite/SqliteInstanceBootstrap.h>
namespace anof::infrastructure::sqlite::detail {
/// 标识测试钩子可观察的三个引导时点。生产工厂不接受回调。
enum class BootstrapPoint { Begun,
                            BeforeAudit,
                            BeforeCommit };
/// 在引导事务内同步执行，返回失败用于阻止该次引导提交。
using BootstrapHook = Result<void> (*)(SqliteConnection&, BootstrapPoint);
/// 创建只对本实例生效的故障测试引导器。
InitResult<std::unique_ptr<InstanceBootstrap>> makeSqliteInstanceBootstrapWith(const SqliteBootstrapOptions&, BootstrapHook);
}  // namespace anof::infrastructure::sqlite::detail
