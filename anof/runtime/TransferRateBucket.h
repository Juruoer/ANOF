#pragma once
#include <anof/application/ports/TransferByteAllowance.h>
#include <anof/domain/transfer/TransferPolicySettings.h>
#include <muduox/net/EventLoop.h>

#include <deque>
#include <memory>
#include <optional>

namespace anof::runtime {
class RateStream;
// 每个活动账户、每个方向独占一个桶。新桶从零开始，反复重连不会获得额外突发。
class TransferRateBucket : public std::enable_shared_from_this<TransferRateBucket> {
public:
    TransferRateBucket(muduox::net::EventLoop&, TransferRate, TransferByteAllowance::Now = TransferByteAllowance::Clock::now,
                       std::shared_ptr<TransferRateBucket> instance = {});
    void configure(TransferRate);
    ~TransferRateBucket();

private:
    friend class RateStream;
    using Clock = TransferByteAllowance::Clock;
    void refill();
    TransferRateBucket& scheduler() { return instance_ ? *instance_ : *this; }
    std::size_t available();
    void refund(std::size_t);
    void schedule();
    void dispatch();
    void remove(RateStream*);
    muduox::net::EventLoop& loop_;
    TransferByteAllowance::Now now_;
    Clock::time_point last_;
    double rate_ = 0, credit_ = 0;
    // 有实例限速时由实例轮转账户，否则账户独立调度。流持有账户，账户持有实例。
    std::shared_ptr<TransferRateBucket> instance_;
    std::deque<TransferRateBucket*> ready_;
    std::deque<RateStream*> waiting_;
    RateStream* turn_ = nullptr;
    std::optional<muduox::net::TimerId> timer_;
};
class RateStream final : public TransferByteAllowance {
public:
    explicit RateStream(std::shared_ptr<TransferRateBucket> bucket) : bucket_(std::move(bucket)) {}
    ~RateStream() override { cancel(); }
    std::size_t acquire(std::size_t wanted, std::function<void()> wake) override;
    void settle(std::size_t accepted) override;
    void cancel() override;
    bool waiting() const { return static_cast<bool>(wake_); }
    std::shared_ptr<TransferRateBucket> bucket() const { return bucket_; }

private:
    friend class TransferRateBucket;
    std::shared_ptr<TransferRateBucket> bucket_;
    std::function<void()> wake_;
    std::size_t granted_ = 0;
    bool chargedUser_ = false;
};
// 流状态和 HTTP 各持有一端，任一端取消立即移除唤醒。
class RateAllowance final : public TransferByteAllowance {
public:
    explicit RateAllowance(std::shared_ptr<RateStream> stream) : stream_(std::move(stream)) {}
    ~RateAllowance() override { cancel(); }
    std::size_t acquire(std::size_t n, std::function<void()> wake) override { return stream_->acquire(n, std::move(wake)); }
    void settle(std::size_t n) override { stream_->settle(n); }
    void cancel() override { stream_->cancel(); }
private:
    std::shared_ptr<RateStream> stream_;
};
}  // namespace anof::runtime
