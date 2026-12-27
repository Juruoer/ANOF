// 定义同一方向的共享速率预算和每条流的申请、结算与取消接口。

#pragma once
#include <anof/application/ports/TransferByteAllowance.h>
#include <anof/domain/transfer/TransferPolicySettings.h>
#include <muduox/net/EventLoop.h>

#include <deque>
#include <memory>
#include <optional>

namespace anof::runtime {
class RateStream;

/// 按单调时间补充可传输的字节额度，并在等待的流之间分配。配置实例总速率时还要向上级桶申请。
/// 同一账户同一方向的流共享一个桶。新桶从零开始，反复重连不会获得额外突发额度。
class TransferRateBucket : public std::enable_shared_from_this<TransferRateBucket> {
public:
    /// 通过注入的单调时钟计算额度，指定有效的实例桶后还要服从实例总速率。
    TransferRateBucket(muduox::net::EventLoop&, TransferRate, TransferByteAllowance::Now = TransferByteAllowance::Clock::now,
                       std::shared_ptr<TransferRateBucket> instance = {});

    /// 在所属循环调整限速，后续申请按新速率分配。
    void configure(TransferRate);
    ~TransferRateBucket();

private:
    friend class RateStream;

    /// 以单调时间度量额度补充间隔。
    using Clock = TransferByteAllowance::Clock;

    /// 把上次补充后的时间换算为可用字节。
    void refill();

    /// 存在实例桶时由上层决定账户间的轮次。
    TransferRateBucket& scheduler() { return instance_ ? *instance_ : *this; }

    /// 返回当前可授予的整字节数。
    std::size_t available();

    /// 退回本次授予但未使用的字节。
    void refund(std::size_t);

    /// 为等待中的流安排唤醒，避免重复注册定时器。
    void schedule();

    /// 选择下一条可运行的流并交还执行权。
    void dispatch();

    /// 撤销流的等待及其尚未使用的轮次。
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

/// 为一条传输流申请字节额度、安排重试并按实际用量结算。
/// 一条传输流只能有一笔在途额度或一个待唤醒请求。
class RateStream final : public TransferByteAllowance {
public:
    explicit RateStream(std::shared_ptr<TransferRateBucket> bucket) : bucket_(std::move(bucket)) {}
    ~RateStream() override { cancel(); }

    /// 申请不超过请求量的字节，返回零时由唤醒通知驱动下一次尝试。
    std::size_t acquire(std::size_t wanted, std::function<void()> wake) override;

    /// 只结算实际消费的部分，未用额度归还对应的桶。
    void settle(std::size_t accepted) override;

    /// 移除唤醒并释放尚未结算的额度，允许重复调用。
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

/// 向 HTTP 读写端提供同一条流的额度接口，使断连和任务取消都能终止等待。
/// 流状态和 HTTP 各持有一端，任一端取消立即移除唤醒。
class RateAllowance final : public TransferByteAllowance {
public:
    explicit RateAllowance(std::shared_ptr<RateStream> stream) : stream_(std::move(stream)) {}
    ~RateAllowance() override { cancel(); }

    /// 申请不超过请求量的字节，返回零时由唤醒通知驱动下一次尝试。
    std::size_t acquire(std::size_t n, std::function<void()> wake) override { return stream_->acquire(n, std::move(wake)); }

    /// 只结算实际消费的部分，未用额度归还对应的桶。
    void settle(std::size_t n) override { stream_->settle(n); }

    /// 移除唤醒并释放尚未结算的额度，允许重复调用。
    void cancel() override { stream_->cancel(); }

private:
    std::shared_ptr<RateStream> stream_;
};
}  // namespace anof::runtime
