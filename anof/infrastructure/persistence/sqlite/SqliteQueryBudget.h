// 通过连接进度回调限制单次列表查询的指令与时间开销。

#pragma once
#include <anof/domain/drive/TreePolicy.h>
#include <anof/infrastructure/persistence/sqlite/SqliteConnection.h>
#include <sqlite3.h>

#include <algorithm>
namespace anof::infrastructure::sqlite::detail {
/// 限制单次查询的 SQLite 指令数和耗时。构造时安装进度回调，查询后可检查是否超限。
/// 当前作用域独占连接的回调位置，析构时移除回调，不能与其他进度处理器嵌套。
class QueryGuard {
public:
    /// 立即安装连接级进度回调，不允许在同一连接上嵌套。
    QueryGuard(SqliteConnection& c, QueryBudget b)
        : db_(c.handle()),
          budget_(b),
          start_(std::chrono::steady_clock::now()),
          quantum_(std::min<std::uint64_t>(1000, std::max<std::uint64_t>(1, b.instructions))) {
        sqlite3_progress_handler(db_, static_cast<int>(quantum_), progress, this);
    }
    ~QueryGuard() { sqlite3_progress_handler(db_, 0, nullptr, nullptr); }
    /// 返回进度回调是否实际请求了 SQLite 中断。
    bool interrupted() const noexcept { return limited_; }
    /// 同时检查已触发的指令限制和本次查询的墙钟耗时。
    bool exceeded() { return limited_ || std::chrono::steady_clock::now() - start_ >= budget_.elapsed; }
    /// 只有预算实际耗尽时才把数据库错误归类为查询超限。
    Error error(Error e) { return exceeded() ? Error{ ErrorCode::QueryLimitExceeded } : e; }

private:
    /// 累计已执行的指令数并检查预算，返回非零让 SQLite 中断查询。
    static int progress(void* p) {
        auto& self = *static_cast<QueryGuard*>(p);
        self.instructions_ += self.quantum_;
        self.limited_ = self.instructions_ >= self.budget_.instructions || self.exceeded();
        return self.limited_;
    }
    sqlite3* db_;
    QueryBudget budget_;
    std::chrono::steady_clock::time_point start_;
    const std::uint64_t quantum_;
    std::uint64_t instructions_ = 0;
    bool limited_ = false;
};
}  // namespace anof::infrastructure::sqlite::detail
