#pragma once

#include <chrono>
#include <cstddef>
#include <functional>

namespace anof {
// Per-stream interface; all calls including wake run on its owner loop. The
// scheduler binds authenticated account and direction when constructing it.
class TransferByteAllowance {
public:
    using Clock = std::chrono::steady_clock;
    using Now = std::function<Clock::time_point()>;
    virtual ~TransferByteAllowance() = default;
    // At most one pending wake or grant. A zero grant registers a deferred,
    // one-shot wake; a positive grant (<= wanted) must be settled synchronously.
    virtual std::size_t acquire(std::size_t wanted, std::function<void()> wake) = 0;
    virtual void settle(std::size_t accepted) = 0;
    // Cancels pending wake and returns outstanding credit; safe on repeated close.
    virtual void cancel() = 0;
};
}  // namespace anof
