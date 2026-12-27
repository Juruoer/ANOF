// 提供后台继续处理已受理注销任务的入口。

#pragma once

#include <anof/application/ports/AccountDeletionStore.h>

namespace anof {
/// 一个已完成文件操作的结果；调用者持久复核责任，数据库事务不跨文件 I/O。
Result<void> advanceAccountDeletionBatch(AccountDeletionStore&, const AccountDeletionTask&, UtcTime, Result<void> file);
}  // namespace anof
