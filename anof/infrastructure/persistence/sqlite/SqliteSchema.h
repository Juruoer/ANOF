// 定义当前库的建库、打开以及注销任务重开时的验证范围。

#pragma once

#include <anof/domain/instance/InstanceFormat.h>
#include <anof/infrastructure/persistence/sqlite/SqliteConnection.h>

#include <cstdint>

namespace anof::infrastructure::sqlite {

inline constexpr std::int64_t kSqliteSchemaVersion = kContentSchemaVersion;

/// 在无活动事务且没有用户对象的数据库上原子建立当前结构。
/// 已有当前库只校验；旧/未知/损坏布局拒绝，不升级或重置。
Result<void> createSqliteSchema(SqliteConnection& connection);
/// 只接纳不存在的文件；独占创建 0600 主库，失败保留现场，不删除文件。
/// 实例路径和跨进程 lease 校验属于初始化适配器。
Result<void> createSqliteDatabase(const std::filesystem::path& path, SqliteOptions options = {});
/// 完整核对注销阶段与空间、用量和传输责任，不允许受阻账目例外。
Result<void> verifySqliteDeletionEvidence(SqliteConnection& connection);
/// 区分完整核验与重开已记录账目异常的受阻任务。
enum class DeletionInspection { Full,
                                ReopenTask };
/// 在独立事务中检查数据库及关联证据，不代替引导完整性检查。
Result<void> verifySqliteSchema(SqliteConnection& connection, DeletionInspection inspection = DeletionInspection::Full);
/// 只打开结构检查通过的已有数据库，不创建或迁移文件。
Result<std::unique_ptr<SqliteConnection>> openSqliteDatabase(const std::filesystem::path& path, SqliteOptions options = {});

}  // namespace anof::infrastructure::sqlite
