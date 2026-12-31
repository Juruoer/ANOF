// 为分享领域、持久化和异步端口契约固定时间、身份及完成通知的先后顺序。
#pragma once
#include <anof/application/ports/ShareDispatcher.h>
#include <anof/domain/drive/TreePolicy.h>

namespace anof::testing {
/// 生成可以跨独立连接重新构造的测试标识，末位须为小写十六进制。
template <class T>
T sharingId(char suffix) {
    std::string text = "11111111-1111-4111-8111-111111111110";
    text.back() = suffix;
    return T::parse(text).value();
}

/// 可显式回拨的单线程时钟。用于在事务或任务之间插入权限、到期变化。
struct SharingClock final : Clock {
    UtcTime current{ std::chrono::hours(24) };
    UtcTime now() const override { return current; }
    /// 创建一个有独立登记键的目录分享，不绑定凭据。
    ShareInfo sample() const {
        return { sharingId<ShareId>('1'), sharingId<UserId>('2'), sharingId<OperationId>('3'),
                 sharingId<NodeId>('4'), "photos", NodeKind::Directory, current, current + std::chrono::hours(24), false };
    }
};

/// 批量请求与子树样本共用编号，避免超过十六个节点后出现重复 ID。
inline NodeId sharedNodeId(std::size_t index) {
    return NodeId::parse("11111111-1111-4111-8111-" + std::to_string(100000000000ULL + index)).value();
}

/// 保留原始数组，允许测试在校验之前替换重复项或生成超限批次。
inline std::vector<SharedNodeTarget> sharedTargets(std::size_t count) {
    std::vector<SharedNodeTarget> items;
    for (std::size_t i = 0; i < count; ++i) items.push_back({ sharedNodeId(i) });
    return items;
}

/// 生成包含根在内的扁平目录树，只测试数量边界，不引入深度限制。
inline TreeSnapshot sharedTree(std::size_t count) {
    TreeSnapshot tree{ sharedNodeId(0), {} };
    auto now = SharingClock{}.now();
    for (std::size_t i = 0; i < count; ++i) {
        DirectorySnapshot node{ sharedNodeId(i), sharingId<SpaceId>('1'), i ? tree.root : sharingId<NodeId>('a'),
                                std::to_string(i), sharingId<UserId>('2'), Revision{}, now, now };
        tree.members.push_back({ { std::move(node), DirectoryContent{} }, {} });
    }
    return tree;
}

/// 模拟预览 HEAD 或不支持的探测结果，均不得向协议层交付正文流和速率额度。
inline OpenedDownload previewMetadata(std::size_t bytes, ContentPresentation presentation) {
    Blob blob{ sharingId<BlobId>('3'), FileLength::from(bytes).value(), Sha256::parse(std::string(64, 'a')).value() };
    return { { sharedNodeId(0), "sample", blob }, {}, {}, presentation };
}

/// 在单线程测试中分开受理、启动与交付三个时点。句柄释放后仍可模拟迟到的完成通知。
template <class T>
class PendingCompletion {
    enum class Phase { Queued,
                       Cancelled,
                       Running,
                       Delivered };
    struct Handle final : TaskHandle {
        std::shared_ptr<Phase> phase;
        explicit Handle(std::shared_ptr<Phase> p) : phase(std::move(p)) {}
        std::uint64_t id() const noexcept override { return 1; }
        CancelBeforeStartResult cancelBeforeStart() noexcept override {
            if (*phase == Phase::Running) return CancelBeforeStartResult::AlreadyRunning;
            if (*phase != Phase::Queued) return CancelBeforeStartResult::AlreadyTerminal;
            *phase = Phase::Cancelled;
            return CancelBeforeStartResult::Cancelled;
        }
    };
    std::shared_ptr<Phase> phase_ = std::make_shared<Phase>(Phase::Queued);
    Completion<T> done_;

public:
    /// 此夹具每次只允许一个任务，重复提交同步拒绝。
    TaskSubmission accept(Completion<T> done) {
        if (done_ || *phase_ != Phase::Queued) return SubmitError::QueueFull;
        done_ = std::move(done);
        return AcceptedTask{ std::make_unique<Handle>(phase_) };
    }
    /// 取消抢先时禁止开始实际工作。
    bool start() {
        if (!done_ || *phase_ != Phase::Queued) return false;
        *phase_ = Phase::Running;
        return true;
    }
    /// 显式注入结果或故障。取消获胜时仅通知取消，重复交付返回 false。
    bool finish(Result<T> result) {
        if (!done_ || *phase_ == Phase::Queued || *phase_ == Phase::Delivered) return false;
        auto cancelled = *phase_ == Phase::Cancelled;
        *phase_ = Phase::Delivered;
        auto done = std::move(done_);
        if (cancelled)
            done({ 1, CancelledBeforeStart{} });
        else
            done({ 1, std::move(result) });
        return true;
    }
};
}  // namespace anof::testing
