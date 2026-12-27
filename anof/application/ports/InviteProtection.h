// 将邀请码保护与实例绑定，区分首次创建、正常加载和恢复时的密钥处理。

#pragma once

#include <anof/application/ports/InstanceInitialization.h>
#include <anof/application/ports/OfflineInstanceAccess.h>
#include <anof/domain/identity/InviteHistory.h>
#include <anof/domain/identity/Secrets.h>

namespace anof {
/// 用实例密钥封装和解封可回看的邀请码。
/// 加载时绑定实例。封装与解封都要验证摘要，调用期间不访问文件系统。
class InviteProtection {
public:
    virtual ~InviteProtection() = default;
    virtual InstanceId instance() const noexcept = 0;
    virtual InviteKeyId keyId() const noexcept = 0;

    /// 将邀请码绑定到指定邀请后生成可持久化的密文。
    virtual Result<SealedInvite> seal(InviteId, const SecretToken&, const InviteDigest&) const = 0;

    /// 按绑定信息恢复邀请码，校验失败不得返回猜测的明文。
    virtual Result<SecretToken> open(InviteId, const SealedInvite&, const InviteDigest&) const = 0;
};

/// 按实例和密钥身份加载邀请码保护能力。
class InviteKeyStore {
public:
    virtual ~InviteKeyStore() = default;

    /// 生成并保存此实例的邀请密钥，返回用于数据库绑定的标识。
    /// 仅在新实例引导前创建。补完初始化或加载已有实例时不得重新生成。
    virtual InitResult<InviteKeyId> create(const InitializationLease&) = 0;

    /// 为当前实例加载回看密钥，返回对象须与持久化标识匹配。
    virtual Result<std::unique_ptr<InviteProtection>> load(const InstanceLease&, InstanceId) = 0;

    /// 为恢复出的实例创建新的邀请密钥。
    /// 仅在新恢复目录中调用，须早于恢复数据库的最终确认。
    virtual MaintenanceResult<InviteKeyId> createForRestore(const MaintenanceContext&,
                                                            const MaintenanceDestination&, InstanceId) = 0;
};
}  // namespace anof
