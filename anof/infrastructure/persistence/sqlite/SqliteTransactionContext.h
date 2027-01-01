// 定义仓储共享的单次事务状态和提交前回调约束。

#pragma once
#include <anof/infrastructure/persistence/sqlite/SqliteConnection.h>

#include <functional>

namespace anof::infrastructure::sqlite {

/// 让各仓储共享一次读快照或写事务的连接和失败状态。
/// 每个上下文只能启动一次。写入失败后禁止继续提交，未结束的读写作用域由析构函数收尾。
/// 连接和占用标记由仓储持有，旧上下文不能借后来的事务继续访问。
class SqliteTransactionContext {
public:
    /// 借用连接与所属仓储的占用标记，构造时尚未开始事务。
    SqliteTransactionContext(SqliteConnection& connection, bool& storeActive) : connection_(connection), storeActive_(storeActive) {}
    /// 只清理本对象尚未结束的事务，不处理同一连接后续的工作。
    ~SqliteTransactionContext();
    SqliteTransactionContext(const SqliteTransactionContext&) = delete;
    SqliteTransactionContext& operator=(const SqliteTransactionContext&) = delete;

    /// 尝试启动一次写事务，不能重复使用本上下文。
    Result<void> begin();
    /// 取得只读作用域，析构时恢复连接模式。
    Result<void> beginRead();
    /// 同时检查作用域、连接可用性和数据库事务状态。
    Result<void> requireOpen();
    /// 检查关联状态后提交当前写事务，检查失败时回滚。
    /// 对已打开的写事务，即使检查失败也同步调用传入的 beforeCommit，不保留回调。
    Result<void> commit(const std::function<Result<void>()>& beforeCommit = {});
    /// 保留原始错误并阻止本事务继续写入或成功提交。
    Error fail(Error error);
    /// 从错误码构造失败结果，同时标记当前活动事务失败。
    Error fail(ErrorCode code) { return fail(Error{ code }); }
    /// 只读查询被预算回调中断后，仍持有原快照时允许后续查询。写事务不能从失败中恢复。
    void finishInterruptedRead() {
        if (open_ && readOnly_ && connection_.usable() && connection_.inTransaction()) failed_ = false;
    }
    /// 借用底层连接，调用者仍须先确认当前作用域有效。
    SqliteConnection& connection() { return connection_; }

private:
    SqliteConnection& connection_;
    bool& storeActive_;
    bool open_ = false;
    bool started_ = false;
    bool failed_ = false;
    bool readOnly_ = false;
};

}  // namespace anof::infrastructure::sqlite
