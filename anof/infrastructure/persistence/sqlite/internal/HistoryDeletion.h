// 提供带可缩小证据预算的删除操作，供真实事务及小规模边界夹具共用。
#pragma once
#include <anof/infrastructure/persistence/sqlite/SqliteUploadRepository.h>

namespace anof::infrastructure::sqlite::detail {
/// 在现有写事务中删除历史。预算不得大于实例保护上限，满时只尝试一次有界清理。
Result<void> deleteUploadHistory(SqliteTransactionContext&, UserId, UploadId, RequestId, UtcTime, std::size_t limit);
}  // namespace anof::infrastructure::sqlite::detail
