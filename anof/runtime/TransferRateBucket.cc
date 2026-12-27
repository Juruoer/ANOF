#include <anof/runtime/TransferRateBucket.h>

#include <algorithm>
#include <cassert>
#include <utility>

namespace anof::runtime {
namespace {
// 单轮最多分配一个调度单位，空闲时间不能累积为无界突发。
constexpr std::size_t quantum = 65536;
}  // namespace
TransferRateBucket::TransferRateBucket(muduox::net::EventLoop& loop, TransferRate rate, TransferByteAllowance::Now now,
                                       std::shared_ptr<TransferRateBucket> instance)
    : loop_(loop), now_(std::move(now)), last_(now_()), rate_(static_cast<double>(rate.value()) * 1024), instance_(instance && instance->rate_ ? std::move(instance) : nullptr) {}
TransferRateBucket::~TransferRateBucket() {
    if (timer_) loop_.cancel(*timer_);
}
void TransferRateBucket::refill() {
    const auto t = now_();
    credit_ = std::min(std::min(rate_, double(quantum)), credit_ + rate_ * std::chrono::duration<double>(t - last_).count());
    last_ = t;
}
std::size_t TransferRateBucket::available() {
    refill();
    return rate_ ? static_cast<std::size_t>(credit_) : quantum;
}
void TransferRateBucket::refund(std::size_t unused) {
    credit_ = std::min(std::min(rate_, double(quantum)), credit_ + static_cast<double>(unused));
}
void TransferRateBucket::configure(TransferRate rate) {
    refill();
    rate_ = static_cast<double>(rate.value()) * 1024;
    credit_ = std::min(credit_, std::min(rate_, double(quantum)));
    scheduler().schedule();
}
void TransferRateBucket::remove(RateStream* stream) {
    auto& pool = scheduler();
    waiting_.erase(std::remove(waiting_.begin(), waiting_.end(), stream), waiting_.end());
    if (pool.turn_ == stream) pool.turn_ = nullptr;
    if (waiting_.empty())
        pool.ready_.erase(std::remove(pool.ready_.begin(), pool.ready_.end(), this), pool.ready_.end());
    if (pool.ready_.empty() && pool.timer_) {
        loop_.cancel(*pool.timer_);
        pool.timer_.reset();
    }
}
void TransferRateBucket::schedule() {
    if (timer_ || ready_.empty()) return;
    const double delay = rate_ ? std::clamp(65536. / rate_, .001, .010) : .001;
    timer_ = loop_.runAfter(delay, [weak = weak_from_this()] {
        auto pool = weak.lock();
        if (!pool) return;
        pool->timer_.reset();
        pool->dispatch();
        pool->schedule();
    });
}
void TransferRateBucket::dispatch() {
    // 通知只给一次优先重试机会。若 writer 尚未恢复可写，下一轮可选其他流。
    turn_ = nullptr;
    if (!available()) return;
    for (auto n = ready_.size(); n; --n) {
        auto* user = ready_.front();
        ready_.pop_front();
        if (!user->available()) {
            ready_.push_back(user);
            continue;
        }
        auto* next = user->waiting_.front();
        user->waiting_.pop_front();
        if (!user->waiting_.empty()) ready_.push_back(user);
        turn_ = next;
        auto wake = std::exchange(next->wake_, {});
        if (wake) wake();
        return;
    }
}
std::size_t RateStream::acquire(std::size_t wanted, std::function<void()> wake) {
    if (!bucket_ || !wanted || granted_ || wake_) return 0;
    auto& user = *bucket_;
    auto& pool = user.scheduler();
    const bool priority = pool.turn_ == this;
    if (priority) pool.turn_ = nullptr;
    if (priority || (pool.ready_.empty() && !pool.turn_) || (!user.rate_ && !pool.rate_)) {
        auto amount = std::min(wanted, user.available());
        if (user.instance_) amount = std::min(amount, pool.available());
        if (amount) {
            granted_ = amount;
            chargedUser_ = user.rate_ != 0;
            if (chargedUser_) user.credit_ -= static_cast<double>(amount);
            if (user.instance_) pool.credit_ -= static_cast<double>(amount);
            return amount;
        }
    }
    if (wake) {
        wake_ = std::move(wake);
        if (user.waiting_.empty()) pool.ready_.push_back(&user);
        user.waiting_.push_back(this);
        pool.schedule();
    }
    return 0;
}
void RateStream::settle(std::size_t accepted) {
    if (!bucket_) return;
    assert(accepted <= granted_);
    const auto unused = granted_ - accepted;
    if (chargedUser_) bucket_->refund(unused);
    if (bucket_->instance_) bucket_->instance_->refund(unused);
    granted_ = 0;
}
void RateStream::cancel() {
    if (!bucket_) return;
    settle(0);
    bucket_->remove(this);
    bucket_.reset();
    wake_ = {};
}
}  // namespace anof::runtime
