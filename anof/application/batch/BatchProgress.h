// 按输入位置收集批量操作的结果，在停止或耗尽预算时补齐未执行项。

#pragma once

#include <anof/application/batch/BatchCommands.h>

namespace anof {
/// 跟踪批量命令的处理位置和逐项结果，按剩余时间决定是否继续调度。
/// 每轮元数据调度处理一个目标。首次写入前为整批结果预留容量。
template <typename Id, typename Success = std::monostate>
class BatchProgress {
public:
    /// 只用于计算批次执行预算，不受系统校时影响。
    using Clock = std::chrono::steady_clock;

    /// size 应等于目标总数。每次 begin 返回真后只记录当前一项，结束后再 take。
    explicit BatchProgress(std::size_t size) { items_.reserve(size); }
    std::size_t size() const { return items_.size(); }

    /// 移交按输入顺序收集的结果，之后不要继续记录。
    BatchReply<Id, Success> take() { return std::move(items_); }

    /// 保留已经执行的项，用同一停止原因补齐剩余位置。
    template <typename Targets>
    void stop(const Targets& targets, BatchStop reason) {
        for (auto i = size(); i < targets.items().size(); ++i)
            items_.push_back({ targets.items()[i].id, BatchUnexecuted{ reason } });
    }

    /// 首次调用启动预算，每项执行前检查停止信号和时间，返回假时结果已补齐。
    template <typename Targets>
    bool begin(const Targets& targets, const BatchStopSignal& signal, Clock::time_point now) {
        if (!deadline_) deadline_ = now + kBatchExecutionBudget;
        if (signal.requested())
            stop(targets, BatchStop::ServiceUnavailable);
        else if (now >= *deadline_)
            stop(targets, BatchStop::BudgetExceeded);
        return size() < targets.items().size();
    }

    /// 记录当前项结果，遇到提交未知或不能安全继续的错误时停止剩余操作。
    template <typename Targets>
    void record(const Targets& targets, Result<Success> result) {
        const auto id = targets.items()[size()].id;
        if (result) {
            items_.push_back({ id, std::move(result).value() });
            return;
        }
        const auto code = result.error().code;
        if (code == ErrorCode::CommitOutcomeUnknown) {
            items_.push_back({ id, BatchCommitUnknown{} });
            stop(targets, BatchStop::CommitUnknown);
            return;
        }
        items_.push_back({ id, BatchRejected{ code } });
        if (code == ErrorCode::Unauthenticated) stop(targets, BatchStop::AuthorizationChanged);
        if (code == ErrorCode::IntegrityError || code == ErrorCode::InternalError || code == ErrorCode::Retryable ||
            code == ErrorCode::StorageFull) stop(targets, BatchStop::ServiceUnavailable);
    }

private:
    std::optional<Clock::time_point> deadline_;
    BatchReply<Id, Success> items_;
};
}  // namespace anof
