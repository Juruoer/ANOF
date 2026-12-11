#include <anof/runtime/TransferRateBucket.h>

#include <algorithm>
#include <cassert>

namespace anof::runtime {
TransferRateBucket::TransferRateBucket(muduox::net::EventLoop& loop, TransferRate rate, TransferByteAllowance::Now now)
    : loop_(loop), now_(std::move(now)), last_(now_()), rate_(static_cast<double>(rate.value()) * 1024) {}
TransferRateBucket::~TransferRateBucket() {
    if (timer_) loop_.cancel(*timer_);
}
void TransferRateBucket::refill() {
    auto t = now_();
    credit_ = std::min(std::min(rate_, 65536.), credit_ + rate_ * std::chrono::duration<double>(t - last_).count());
    last_ = t;
}
void TransferRateBucket::configure(TransferRate rate) {
    refill();
    rate_ = static_cast<double>(rate.value()) * 1024;
    credit_ = std::min(credit_, std::min(rate_, 65536.));
    schedule();
}
void TransferRateBucket::remove(RateStream* stream) {
    waiting_.erase(std::remove(waiting_.begin(), waiting_.end(), stream), waiting_.end());
    if (turn_ == stream) turn_ = nullptr;
    if (waiting_.empty() && timer_) {
        loop_.cancel(*timer_);
        timer_.reset();
    }
}
void TransferRateBucket::schedule() {
    if (timer_ || waiting_.empty()) return;
    // 合并等待，低速也允许小于一个磁盘块的授予。每次只唤醒队首。
    const double delay = rate_ ? std::clamp(65536. / rate_, .001, .010) : .001;
    timer_ = loop_.runAfter(delay, [weak = weak_from_this()] {
        auto b = weak.lock();
        if (!b) return;
        b->timer_.reset();
        b->refill();
        if (!b->waiting_.empty() && (!b->rate_ || b->credit_ >= 1)) {
            auto* next = b->waiting_.front();
            b->waiting_.pop_front();
            b->turn_ = next;
            auto wake = std::move(next->wake_);
            if (wake) wake();
        }
        b->schedule();
    });
}
std::size_t RateStream::acquire(std::size_t wanted, std::function<void()> wake) {
    if (!bucket_ || !wanted || granted_ || wake_) return 0;
    auto& b = *bucket_;
    b.refill();
    if (!b.rate_ || (b.turn_ == this || (!b.turn_ && b.waiting_.empty()))) {
        auto allowed = b.rate_ ? std::min(wanted, static_cast<std::size_t>(b.credit_)) : wanted;
        if (b.turn_ == this) b.turn_ = nullptr;
        if (allowed) {
            granted_ = allowed;
            if (b.rate_) b.credit_ -= static_cast<double>(allowed);
            return allowed;
        }
    }
    wake_ = std::move(wake);
    b.waiting_.push_back(this);
    b.schedule();
    return 0;
}
void RateStream::settle(std::size_t accepted) {
    if (!bucket_) return;
    assert(accepted <= granted_);
    if (bucket_->rate_) bucket_->credit_ += static_cast<double>(granted_ - accepted);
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
