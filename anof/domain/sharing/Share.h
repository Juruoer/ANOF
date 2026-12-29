// 描述分享的持久状态、失效原因和访问者可见的节点投影。
#pragma once
#include <anof/core/Clock.h>
#include <anof/core/Id.h>
#include <anof/domain/drive/Trash.h>
#include <anof/domain/sharing/SharingSettings.h>
#include <anof/domain/transfer/TransferValues.h>

#include <optional>
#include <string>

namespace anof {
/// 恢复失效只用于从备份重新发布的历史。暂停由账户状态决定，不改变分享本身。
enum class ShareState { Active,
                        Revoked,
                        Expired,
                        Restored };
/// 表示首次失效原因及历史保留期起点。未失效记录不持有这个值。
struct ShareInvalidation {
    ShareState reason;
    UtcTime at;
};
/// 近似事件数，不是独立访问者人数或下载完成数。
using ShareCount = Quantity<struct ShareCountTag>;
/// 一条可供本人查询的分享记录。名称是创建时的快照，实际访问必须重读节点及祖先链。
/// 历史允许源节点已删除。密码保护标志随历史保留，不证明密码材料仍可用。
struct ShareInfo {
    ShareId id;
    UserId owner;
    OperationId clientShareId;
    NodeId node;
    std::string name;
    NodeKind kind;
    UtcTime createdAt, expiresAt;
    bool passwordProtected;
    std::optional<ShareInvalidation> invalidation{};
    ShareCount accessCount{}, downloadCount{};

    /// 从备份恢复的历史没有链接材料，已撤销或已过期的原件仍可回看。
    bool linkAvailable = true;

    /// 校验记录的时间顺序和失效原因，不检查需要实时查询的账户或节点。
    bool validLifecycle() const noexcept;
    /// 即使尚未巡检，到期时刻起也不再占用名额。已确认失效的记录不因时间回拨而复活。
    ShareState state(UtcTime now) const noexcept;
    /// 自然到期优先于迟到的撤销或恢复。重复操作返回原来的原因和时间。
    Result<ShareInvalidation> invalidate(ShareState reason, UtcTime now) const;
    /// 计算当前保留策略下最早可清理的时刻；仍活动时返回空值。
    Result<std::optional<UtcTime>> forgetAfter(UtcTime now, ShareDays retention) const;
};

/// 创建时固定到期时间。拒绝超过实例上限的天数及不可表示的时刻。
Result<UtcTime> shareExpiry(UtcTime now, std::optional<ShareDays> days, const SharingSettings&);
/// 为已经通过权限复核的链接计算短期访问截止时间，不得超过链接寿命。
Result<UtcTime> visitExpiry(const ShareInfo&, UtcTime now, VisitMinutes);
/// 上传或文件节点的完整路径不能随此视图返回。文件有长度，目录没有。
struct SharedNode {
    NodeId id;
    std::string name;
    NodeKind kind;
    std::optional<FileLength> size;
};
/// 按准入时点计算活动名额，包含暂时禁用的所有者。
struct ShareCounts {
    ShareCount user, total;
    /// 任一层已满均应拒绝新建。撤销和到期不依赖此检查。
    bool full(const SharingSettings& s) const noexcept {
        return user.value() >= s.maxActiveSharesPerUser.value() || total.value() >= s.maxActiveSharesTotal.value();
    }
};
}  // namespace anof
