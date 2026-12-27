// 限定内部诊断字段，分离底层错误号和业务错误分类。

#pragma once

#include <anof/core/Error.h>

namespace anof::infrastructure::sqlite {

/// 标明数据库错误发生在哪个操作，提交阶段另需判断效果是否已知。
enum class SqliteOperation { Open,
                             Configure,
                             Prepare,
                             Bind,
                             Step,
                             Begin,
                             Commit,
                             Rollback };

/// 记录 SQLite 操作阶段与错误号，不携带 SQL、路径或绑定凭据。
struct SqliteDiagnostic {
    SqliteOperation operation = SqliteOperation::Open;
    int extendedCode = 0;
};

/// 将 SQLite 错误映射为业务错误。提交失败且不能证明未提交时优先返回 CommitOutcomeUnknown。
Error sqliteError(int extendedCode, SqliteOperation operation, bool knownNotCommitted = true);

}  // namespace anof::infrastructure::sqlite
