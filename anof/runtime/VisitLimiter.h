// 在所属循环按单调时间限制分享兑换，独立于账户登录预算。
#pragma once
#include <anof/core/Id.h>
#include <anof/domain/identity/AuthenticationSource.h>

#include <algorithm>
#include <chrono>
#include <optional>
#include <vector>

namespace anof::runtime {
/// 每个桶记录全部额度补满的时刻。只有完全补满的桶才能淘汰，避免更换链接重置来源预算。
class VisitLimiter {
public:
    using Time = std::chrono::steady_clock::time_point;
    /// 全局、来源、来源与分享三层均有余额才放行。每个尝试消耗仍有余额的层级。
    bool allow(AuthenticationSource source, ShareId id, Time now) {
        using namespace std::chrono_literals;
        const bool global = charge(global_, now, 125ms, 32);
        entries_.erase(std::remove_if(entries_.begin(), entries_.end(), [now](const auto& e) { return e.full <= now; }), entries_.end());
        const bool peer = chargeSource(source, {}, now, 1s, 8);
        const bool link = chargeSource(source, id, now, 5s, 5);
        return global && peer && link;
    }

private:
    struct Entry {
        AuthenticationSource source;
        std::optional<ShareId> id;
        Time full;
    };
    Time global_ = Time::min();
    std::vector<Entry> entries_;
    static bool charge(Time& full, Time now, std::chrono::milliseconds cost, int capacity) {
        if (full > now + cost * (capacity - 1)) return false;
        full = std::max(now, full) + cost;
        return true;
    }
    bool chargeSource(AuthenticationSource source, std::optional<ShareId> id, Time now, std::chrono::milliseconds cost, int capacity) {
        for (auto& item : entries_)
            if (item.source == source && item.id == id) return charge(item.full, now, cost, capacity);
        if (entries_.size() >= 4096) return false;
        entries_.push_back({ source, id, now + cost });
        return true;
    }
};
}  // namespace anof::runtime
