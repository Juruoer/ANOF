// 在调用方已经授权的快照内查询个人记录、管理历史与存储组成。
#pragma once
#include <anof/application/ports/ActivityRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteQueryBudget.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransactionContext.h>
#include <anof/infrastructure/persistence/sqlite/SqliteValue.h>
namespace anof::infrastructure::sqlite::detail {
/// 按原始账户标识归并个人可见的事件。
Result<Page<SecurityEvent, ActivityPosition>> securityEvents(SqliteTransactionContext&, const ActivityQuery&);
/// 仅从管理白名单投影事件，按公开操作者与目标过滤。
Result<Page<AdminAuditEvent, ActivityPosition>> auditEvents(SqliteTransactionContext&, const ActivityQuery&);
/// 在同一进度预算内核对两树、物理对象、上传和回收账目。
Result<StorageComposition> storageComposition(SqliteTransactionContext&, UtcTime, QueryBudget);

namespace activity {
/// 将内部解码失败交由查询边界统一处理。
template <class T>
T take(Result<T> r) {
    if (!r) throw r.error();
    return std::move(r).value();
}
inline void ensure(bool ok, ErrorCode error = ErrorCode::IntegrityError) {
    if (!ok) throw Error{ error };
}
/// 所有语句和归并共享同一个时间、指令及候选上限，离开时移除连接回调。
template <class T, class Work>
Result<T> bounded(SqliteTransactionContext& ctx, QueryBudget budget, Work work) {
    auto open = ctx.requireOpen();
    if (!open) return open.error();
    if (!validateQueryBudget(budget)) return ErrorCode::InvalidArgument;
    QueryGuard guard(ctx.connection(), budget);
    try {
        auto consume = [&] {
            ensure(budget.candidates && !guard.exceeded(), ErrorCode::QueryLimitExceeded);
            --budget.candidates;
        };
        auto result = work(consume);
        if (guard.exceeded()) return ErrorCode::QueryLimitExceeded;
        return result;
    } catch (Error e) {
        if (guard.interrupted()) ctx.finishInterruptedRead();
        return guard.error(e);
    } catch (const std::bad_alloc&) {
        return ErrorCode::InternalError;
    }
}
}  // namespace activity
}  // namespace anof::infrastructure::sqlite::detail
