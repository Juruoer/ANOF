// 声明提交与启动共用的目录成员检查。

#pragma once
#include <anof/infrastructure/persistence/sqlite/SqliteConnection.h>
namespace anof::infrastructure::sqlite {
/// 写事务提交与启动检查共用回收站成员验证，发现矛盾时不修改数据。
Result<void> verifyDriveMembership(SqliteConnection&);
}  // namespace anof::infrastructure::sqlite
