// 声明启动和提交时复用的浏览证据检查。

#pragma once
#include <anof/infrastructure/persistence/sqlite/SqliteConnection.h>
namespace anof::infrastructure::sqlite {
/// 在当前连接上核验上传历史隐藏时间和回收站原路径证据。可在事务内调用，不改写数据。
Result<void> verifySqliteBrowseEvidence(SqliteConnection&);
}  // namespace anof::infrastructure::sqlite
