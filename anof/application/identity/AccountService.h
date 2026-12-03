#pragma once

#include <anof/application/RequestContext.h>
#include <anof/application/batch/BatchCommands.h>
#include <anof/application/identity/AccountDeletionCommands.h>
#include <anof/domain/identity/AccountDeletion.h>
#include <anof/application/ports/MetadataStore.h>
#include <anof/application/ports/PasswordHasher.h>

namespace anof {
// 自有值；不保留数据库快照。只在 metadata worker 准备和最终复验。
struct PasswordChangePreparation {
    LoginName login;
    PasswordSnapshot password;
};
// 密码 worker 签发，元数据 worker 仅取得已验证的身份与条件，不持有明文或哈希。
class VerifiedDeletionAdministrator {
public:
    static Result<VerifiedDeletionAdministrator> verify(PasswordHasher&, const PasswordInput&, const PasswordSnapshot&);
    const UserId userId;
    const PasswordExpectation expected;

private:
    explicit VerifiedDeletionAdministrator(const PasswordSnapshot& prior)
        : userId(prior.userId), expected{ prior.passwordVersion, prior.authEpoch, prior.userRevision } {}
};

class AccountService {
public:
    AccountService(MetadataStore& store, Clock& clock) : store_(store), clock_(clock) {}
    Result<UserProfile> execute(const RequestContext&, UpdateDisplayNameCommand);
    Result<AdminUserView> execute(const RequestContext&, GetUserCommand);
    Result<AdminUserView> execute(const RequestContext&, SetUserEnabledCommand, const Principal* batchActor = nullptr);
    Result<ManagedQuota> execute(const RequestContext&, GetQuotaCommand);
    Result<ManagedQuota> execute(const RequestContext&, SetQuotaLimitCommand);
    Result<AccountDeletionStatus> execute(const RequestContext&, GetAccountDeletion);
    Result<Principal> batchAdministrator(const RequestContext&);
    Result<BoundDeletionPage> execute(const RequestContext&, ListDeletions);
    Result<PasswordChangePreparation> prepareBatchDeletion(const RequestContext&);
    Result<AccountDeletionStatus> completeBatchDeletion(const RequestContext&, const ConditionalTarget<UserId, AccountCondition>&,
                                                         const VerifiedDeletionAdministrator&);
    Result<PasswordChangePreparation> prepareDeletion(const RequestContext&, const RequestAccountDeletion&);
    Result<AccountDeletionStatus> completeDeletion(const RequestContext&, const RequestAccountDeletion&,
                                                    const PasswordChangePreparation&, bool verified);
    Result<PasswordChangePreparation> preparePasswordChange(const RequestContext&, const AccountCondition&);
    // hash 缺省表示旧密码验证失败；仍先最终认证，避免将已失效 Session 报为密码错误。
    Result<void> completePasswordChange(const RequestContext&, const AccountCondition&,
                                        const PasswordChangePreparation&, std::optional<EncodedPasswordHash> hash);

private:
    MetadataStore& store_;
    Clock& clock_;
};
}  // namespace anof
