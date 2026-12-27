// 协调账户管理、额度调整和需要再次验证密码的敏感操作。

#pragma once

#include <anof/application/RequestContext.h>
#include <anof/application/batch/BatchCommands.h>
#include <anof/application/identity/AccountDeletionCommands.h>
#include <anof/application/ports/MetadataStore.h>
#include <anof/application/ports/PasswordHasher.h>
#include <anof/domain/identity/AccountDeletion.h>

namespace anof {
/// 保存改密或注销前提取的验密材料，供口令线程在事务外使用。
/// 元数据线程在提交时重新核对账户状态，不依赖准备阶段的数据库连接。
struct PasswordChangePreparation {
    LoginName login;
    PasswordSnapshot password;
};

/// 携带管理员通过验密时的身份，供逐项注销时复核。
/// 密码 worker 签发，元数据 worker 仅取得已验证的身份与条件，不持有明文或哈希。
class VerifiedDeletionAdministrator {
public:
    /// 在事务外验证管理员密码，成功后保留待复核的账户版本。
    static Result<VerifiedDeletionAdministrator> verify(PasswordHasher&, const PasswordInput&, const PasswordSnapshot&);
    const UserId userId;
    const PasswordExpectation expected;

private:
    explicit VerifiedDeletionAdministrator(const PasswordSnapshot& prior)
        : userId(prior.userId), expected{ prior.passwordVersion, prior.authEpoch, prior.userRevision } {}
};

/// 管理账户资料、状态、额度和密码，受理注销请求并查询清理进度。
/// 修改密码和注销分为准备与提交两步。事务外验密后，提交时重新核对操作者和写入条件。
class AccountService {
public:
    AccountService(MetadataStore& store, Clock& clock) : store_(store), clock_(clock) {}

    /// 修改当前账户的显示名称，保留登录名。
    Result<UserProfile> execute(const RequestContext&, UpdateDisplayNameCommand);

    /// 以管理员身份读取指定账户。
    Result<AdminUserView> execute(const RequestContext&, GetUserCommand);

    /// 按预期版本启用或禁用目标账户。
    Result<AdminUserView> execute(const RequestContext&, SetUserEnabledCommand, const Principal* batchActor = nullptr);

    /// 查询指定范围的用量、预留和限额。
    Result<ManagedQuota> execute(const RequestContext&, GetQuotaCommand);

    /// 按预期版本修改逻辑额度上限。
    Result<ManagedQuota> execute(const RequestContext&, SetQuotaLimitCommand);

    /// 读取指定注销任务的进度与阻塞原因。
    Result<AccountDeletionStatus> execute(const RequestContext&, GetAccountDeletion);

    /// 确认批量操作的发起人具备管理员权限。
    Result<Principal> batchAdministrator(const RequestContext&);

    /// 按可选状态分页读取注销任务。
    Result<BoundDeletionPage> execute(const RequestContext&, ListDeletions);

    /// 批次复用管理员验密结果，每个目标仍须在各自事务内核对身份和版本。
    Result<PasswordChangePreparation> prepareBatchDeletion(const RequestContext&);

    /// 复核验密时的版本并为单个目标受理注销。
    Result<AccountDeletionStatus> completeBatchDeletion(const RequestContext&, const ConditionalTarget<UserId, AccountCondition>&,
                                                        const VerifiedDeletionAdministrator&);

    /// 取出本次注销所需的验密快照，返回后再计算密码。
    Result<PasswordChangePreparation> prepareDeletion(const RequestContext&, const RequestAccountDeletion&);

    /// 根据验密结果重新检查身份和目标，受理后由后台推进清理。
    Result<AccountDeletionStatus> completeDeletion(const RequestContext&, const RequestAccountDeletion&,
                                                   const PasswordChangePreparation&, bool verified);

    /// 读取旧密码快照，供事务外验证和生成新密码摘要。
    Result<PasswordChangePreparation> preparePasswordChange(const RequestContext&, const AccountCondition&);

    /// hash 缺省表示旧密码验证失败；仍先最终认证，避免将已失效 Session 报为密码错误。
    Result<void> completePasswordChange(const RequestContext&, const AccountCondition&,
                                        const PasswordChangePreparation&, std::optional<EncodedPasswordHash> hash);

private:
    MetadataStore& store_;
    Clock& clock_;
};
}  // namespace anof
