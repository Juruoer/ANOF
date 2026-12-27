// 限制 SQLite 进度回调借用维护取消信号与查询预算的时间。

#pragma once
#include <anof/application/ports/OfflineInstanceAccess.h>
#include <anof/domain/drive/TreePolicy.h>
#include <anof/infrastructure/persistence/sqlite/internal/MaintenanceSql.h>
#include <sqlite3.h>

namespace anof::infrastructure::sqlite::maintenance {
/// 在一次维护调用期间检查取消信号与可选的 SQL 查询预算。
/// 安装回调后由 SQLite 同步检查进度。返回前须清除回调，即使连接或事务仍会继续使用。
class CallProgress {
public:
    /// 在本次调用内借用取消标志并安装可选预算，空预算仍检查取消。
    CallProgress(SqliteConnection* db, const MaintenanceContext& call, std::optional<QueryBudget> budget = QueryBudget{})
        : db_(db ? db->handle() : nullptr), cancelled_(call.cancelled), budget_(budget), start_(std::chrono::steady_clock::now()) {
        if (db_) sqlite3_progress_handler(db_, 1000, progress, this);
    }
    ~CallProgress() { clear(); }
    CallProgress(const CallProgress&) = delete;
    CallProgress& operator=(const CallProgress&) = delete;
    /// 移除进度回调并解除对取消标志的借用，重复调用安全。
    void clear() {
        if (db_) sqlite3_progress_handler(db_, 0, nullptr, nullptr);
        db_ = nullptr;
    }
    /// 表示进度回调已观测到取消或预算中断。
    bool interrupted() const { return cancelledSeen_ || limited_; }
    /// 根据实际中断原因区分取消、超限和数据库错误。
    MaintenanceFailure error(const MaintenanceContext& call, ErrorCode e, MaintenanceStage stage) const {
        auto out = failure(call, e, stage);
        if (e != ErrorCode::CommitOutcomeUnknown && interrupted())
            out.code = cancelledSeen_ ? MaintenanceError::Cancelled : MaintenanceError::CheckIncomplete;
        return out;
    }

private:
    /// 检查维护取消信号和剩余预算，决定是否中断 SQL。回调期间不得重入同一连接。
    static int progress(void* data) {
        auto& self = *static_cast<CallProgress*>(data);
        self.cancelledSeen_ = self.cancelled_.load();
        self.instructions_ += 1000;
        self.limited_ = self.budget_ && (self.instructions_ >= self.budget_->instructions ||
                                         std::chrono::steady_clock::now() - self.start_ >= self.budget_->elapsed);
        return self.interrupted();
    }
    sqlite3* db_;
    const std::atomic<bool>& cancelled_;
    std::optional<QueryBudget> budget_;
    std::chrono::steady_clock::time_point start_;
    std::uint64_t instructions_ = 0;
    bool cancelledSeen_ = false, limited_ = false;
};
}  // namespace anof::infrastructure::sqlite::maintenance
