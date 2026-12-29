// 为初始化、离线检查、备份和恢复提供同一套分享材料校验规则。
#pragma once
#include <anof/application/ports/ShareProtection.h>
#include <anof/domain/sharing/Share.h>

namespace anof {
/// 引导和恢复事务写入的绑定。调用方须先在实例锁内完成建钥。
struct ShareBinding {
    InstanceId instance;
    ShareKeyId key;
    /// 同时比对来源实例与加载的密钥，单凭文件存在不能证明可以打开。
    bool matches(const ShareProtection& protection) const noexcept {
        return instance == protection.instance() && key.bytes == protection.keyId().bytes;
    }
};

/// 区分在线原件、已去凭据的备份和已发布的恢复历史。单凭撤销原因无法判断材料应否存在。
enum class ShareOrigin { Original,
                         Backup,
                         RestoredHistory };

/// 由适配器逐行提供，不能用合计数掩盖单条记录缺失或多余的凭据。
struct ShareEvidence {
    ShareOrigin origin;
    bool hasDigest, hasSealedToken, hasPasswordHash;
    /// 检查材料与记录的对应关系。原件还须单独核验封装和摘要。
    bool validFor(const ShareInfo& info) const noexcept {
        if (!info.validLifecycle() || hasDigest != hasSealedToken) return false;
        if (origin == ShareOrigin::Original)
            return info.linkAvailable && hasDigest && hasPasswordHash == info.passwordProtected &&
                   (!info.invalidation || info.invalidation->reason != ShareState::Restored);
        return !info.linkAvailable && !hasDigest && !hasPasswordHash &&
               (origin == ShareOrigin::Backup || (origin == ShareOrigin::RestoredHistory && info.invalidation.has_value()));
    }
};

/// 恢复只处理已验证无凭据的副本。先按备份时刻固定自然过期，避免恢复时回拨改变历史。
inline Result<ShareInfo> restoreShareHistory(ShareInfo info, UtcTime captured, UtcTime restored) {
    if (!info.validLifecycle()) return ErrorCode::IntegrityError;
    // 备份时已到期则固定原到期时刻，其他记录按恢复时刻作废。
    auto event = info.invalidate(ShareState::Restored, captured >= info.expiresAt ? captured : restored);
    if (!event) return event.error();
    info.invalidation = event.value();
    info.linkAvailable = false;
    return info;
}

/// 由离线适配器在现有检查或快照流程内实现，不能通过在线连接访问备份。
class ShareInspection {
public:
    virtual ~ShareInspection() = default;
    /// 对持锁源实例核对密钥、历史来源、活动节点和材料，失败时不得修复或换钥。
    virtual MaintenanceResult<void> inspectShares(const MaintenanceContext&, const InstanceLease&, const ShareProtection&) = 0;
    /// 检查规范化副本仅含历史元数据，不允许保留原绑定或任何访问材料。
    virtual MaintenanceResult<void> verifyShareBackup(const MaintenanceContext&, const MaintenanceDestination&) = 0;
};
}  // namespace anof
