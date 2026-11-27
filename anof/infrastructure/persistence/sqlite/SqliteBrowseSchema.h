#pragma once
#include <anof/infrastructure/persistence/sqlite/SqliteConnection.h>
namespace anof::infrastructure::sqlite {
// 可在事务内核验两个从属集合；不改变数据。
Result<void> verifySqliteBrowseEvidence(SqliteConnection&);
}  // namespace anof::infrastructure::sqlite
