// 在所属事件循环上为一条传输流申请、结算或归还字节额度。

#pragma once

#include <chrono>
#include <cstddef>
#include <functional>

namespace anof {
/// 包括唤醒回调在内的所有操作都在流所属的事件循环上执行。
/// 调度器创建对象时绑定已认证的账户和传输方向。
class TransferByteAllowance {
public:
    /// 使用单调时钟计算额度补充间隔。
    using Clock = std::chrono::steady_clock;

    /// 提供单调时间，测试可在不等待真实时间的情况下推进额度。
    using Now = std::function<Clock::time_point()>;
    virtual ~TransferByteAllowance() = default;

    /// 同时只能有一个待唤醒请求或一笔未结算额度。返回零时登记一次延后唤醒，
    /// 正数不超过 wanted，调用者须在本轮按实际接收量结算。
    virtual std::size_t acquire(std::size_t wanted, std::function<void()> wake) = 0;

    /// 按本次实际接收的字节结算，归还未使用部分，不得超过获批额度。
    virtual void settle(std::size_t accepted) = 0;

    /// 撤销待唤醒请求并归还未结算额度，重复关闭也安全。
    virtual void cancel() = 0;
};
}  // namespace anof
