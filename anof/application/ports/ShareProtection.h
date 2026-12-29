// 把分享凭据与账户、邀请、文件保护隔离，文件操作仅在实例准备和维护阶段执行。
#pragma once
#include <anof/application/ports/InstanceInitialization.h>
#include <anof/application/ports/OfflineInstanceAccess.h>
#include <anof/domain/sharing/ShareSecrets.h>
namespace anof {
/// 独立于用户和节点分配的链接材料，明文只移交给本次创建的调用者。
struct IssuedShare {
    ShareId id;
    ShareToken token;
    ShareDigest digest;
    SealedShare sealed;
};
/// 签发短期访问资格，只保留摘要用于本进程查找。
struct IssuedVisit {
    VisitToken token;
    VisitDigest digest;
};

/// 使用已加载的实例密钥签发和核验分享凭据。每次回看复核绑定，不在请求事务内访问磁盘。
class ShareProtection {
public:
    virtual ~ShareProtection() = default;
    virtual InstanceId instance() const noexcept = 0;
    virtual ShareKeyId keyId() const noexcept = 0;
    /// 生成一条新链接及其绑定的持久化材料。
    virtual Result<IssuedShare> issue() const = 0;
    /// 回看前验证实例、分享和摘要，材料损坏时禁止输出原文。
    virtual Result<ShareToken> reveal(ShareId, const SealedShare&, const ShareDigest&) const = 0;
    /// 以当前记录的摘要核对访客提交的链接秘密。
    virtual Result<bool> matches(const ShareToken&, const ShareDigest&) const = 0;
    /// 分配独立的访问令牌和查找摘要。
    virtual Result<IssuedVisit> issueVisit() const = 0;
    /// 计算短期凭据的进程内索引。
    virtual Result<VisitDigest> visitDigest(const VisitToken&) const = 0;
};
/// 协调首次建钥、启动加载和新目录恢复。已有实例不能因缺钥而重新生成。
class ShareKeyStore {
public:
    virtual ~ShareKeyStore() = default;
    /// 仅用于首次初始化，在引导事务前写入独立密钥。
    virtual InitResult<ShareKeyId> create(const InitializationLease&) = 0;
    /// 在持锁实例上加载，调用者核对持久绑定后才交给元数据线程。
    virtual Result<std::unique_ptr<ShareProtection>> load(const InstanceLease&, InstanceId) = 0;
    /// 为新恢复目标生成独立密钥，禁止将旧链接重新封装为有效凭据。
    virtual MaintenanceResult<ShareKeyId> createForRestore(const MaintenanceContext&, const MaintenanceDestination&, InstanceId) = 0;
};
}  // namespace anof
