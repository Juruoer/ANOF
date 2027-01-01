// 在身份执行器所属循环限制失败事件的写入量，不参与密码验证或登录限流。
#pragma once
#include <anof/core/Id.h>
#include <anof/domain/identity/LoginOrigin.h>

#include <algorithm>
#include <array>
#include <vector>

namespace anof::runtime::internal {
/// 只在投递成功后占用窗口。写入结果不改变窗口，完成回调只归还在途名额。
class FailedLoginWindow {
public:
    using Time = std::chrono::steady_clock::time_point;
    FailedLoginWindow() { entries_.reserve(kFailedLoginKeys); }
    /// 在同一循环同步尝试提交，submit 不得重入或内联调用完成回调。
    template <class Submit>
    bool admit(UserId user, AuthenticationSource source, Time now, Submit submit) {
        if (pending_ >= kFailedLoginOutstanding || (full_ && now - recent_[next_] < std::chrono::seconds(1))) return false;
        entries_.erase(std::remove_if(entries_.begin(), entries_.end(), [now](const Entry& e) { return now - e.at >= kFailedLoginWindow; }), entries_.end());
        if (entries_.size() >= kFailedLoginKeys) return false;
        for (const auto& e : entries_)
            if (e.user == user && e.source == source) return false;
        if (!submit()) return false;
        // 预分配后登记不会抛出，避免已接纳的任务失去停机保护。
        entries_.push_back({ user, source, now });
        recent_[next_] = now;
        next_ = (next_ + 1) % recent_.size();
        if (!next_) full_ = true;
        ++pending_;
        return true;
    }
    /// 每个已接纳任务（含启动前取消）恰好归还一次。
    void complete() noexcept { --pending_; }
    bool idle() const noexcept { return !pending_; }

private:
    struct Entry {
        UserId user;
        AuthenticationSource source;
        Time at;
    };
    std::vector<Entry> entries_;
    std::array<Time, kFailedLoginPerSecond> recent_{};
    std::size_t next_ = 0, pending_ = 0;
    bool full_ = false;
};
}  // namespace anof::runtime::internal
