// 提供后台继续处理已受理注销任务的入口。

#pragma once

#include <anof/application/ports/AccountDeletionStore.h>

namespace anof {
/// 文件操作结束后推进一批注销任务，数据库事务不跨文件 I/O。
/// 按预算清理上传防重证据，仍有证据时只提交本批，不推进任务阶段。
Result<void> advanceAccountDeletionBatch(AccountDeletionStore&, const AccountDeletionTask&, UtcTime, Result<void> file,
                                         PageSize evidenceBatch = PageSize::from(100).value());
}  // namespace anof
