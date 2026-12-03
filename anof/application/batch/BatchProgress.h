#pragma once

#include <anof/application/batch/BatchCommands.h>

namespace anof {
// One metadata turn per target. Reserve all result slots before the first write.
template <typename Id, typename Success = std::monostate>
class BatchProgress {
public:
    using Clock = std::chrono::steady_clock;
    explicit BatchProgress(std::size_t size) { items_.reserve(size); }
    std::size_t size() const { return items_.size(); }
    BatchReply<Id, Success> take() { return std::move(items_); }

    template <typename Targets>
    void stop(const Targets& targets, BatchStop reason) {
        for (auto i = size(); i < targets.items().size(); ++i)
            items_.push_back({ targets.items()[i].id, BatchUnexecuted{ reason } });
    }

    template <typename Targets>
    bool begin(const Targets& targets, const BatchStopSignal& signal, Clock::time_point now) {
        if (!deadline_) deadline_ = now + kBatchExecutionBudget;
        if (signal.requested()) stop(targets, BatchStop::ServiceUnavailable);
        else if (now >= *deadline_) stop(targets, BatchStop::BudgetExceeded);
        return size() < targets.items().size();
    }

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
