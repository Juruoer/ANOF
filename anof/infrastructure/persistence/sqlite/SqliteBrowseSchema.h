#pragma once
#include <anof/infrastructure/persistence/sqlite/SqliteConnection.h>
namespace anof::infrastructure::sqlite {
// 与普通建库入口使用同一当前 schema 6，不升级已有库，也不发布实例标记。
Result<void> createSqliteBrowseSchema(SqliteConnection&);
Result<void> verifySqliteBrowseSchema(SqliteConnection&);
// 可在事务内核验两个从属集合；不改变数据。
Result<void> verifySqliteBrowseEvidence(SqliteConnection&);
}  // namespace anof::infrastructure::sqlite
