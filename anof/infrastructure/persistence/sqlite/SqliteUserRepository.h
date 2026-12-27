// 提供账户资料、凭据和状态变更的事务访问。

#pragma once

#include <anof/application/ports/UserRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransactionContext.h>

namespace anof::infrastructure::sqlite {
/// 按账户身份读取资料和口令快照，按预期版本更新账户状态。
/// 仓储借用所属事务。调用方在事务外计算口令，并在后续写入中复核凭据状态。
class SqliteUserRepository final : public UserRepository {
public:
    SqliteUserRepository(SqliteTransactionContext& context, PasswordHashLimits limits) : context_(context), limits_(limits) {}
    /// 按身份读取账户公开资料，不包含口令散列。
    Result<std::optional<UserProfile>> find(UserId) override;
    /// 分页读取账户资料，调用者仍须先完成权限检查。
    Result<Page<UserProfile, UserListPosition>> list(PageSize, std::optional<UserListPosition>) override;
    /// 按登录名查口令快照供认证使用，计算前应结束快照。
    Result<std::optional<PasswordSnapshot>> findPassword(LoginName) override;
    /// 按不可复用的用户身份重新取得口令快照。
    Result<std::optional<PasswordSnapshot>> findPasswordById(UserId) override;
    /// 统计在册账户，停用仍占名额，已受理注销的账户不再计入。
    Result<UserCount> countUsers() override;
    /// 登记新账户，拒绝占用中的登录名及无效口令编码。
    Result<void> insert(const NewUser&) override;
    /// 按资料版本条件修改显示名。
    Result<UserProfile> setDisplayName(UserId, Revision, DisplayName, UtcTime) override;
    /// 按版本修改启用状态，授权代次与会话处理须保持一致。
    Result<UserProfile> setEnabled(UserId, Revision, bool, UtcTime) override;
    /// 按预期凭据状态替换口令并更新版本与授权代次。
    Result<UserProfile> replacePassword(UserId, const PasswordExpectation&, const EncodedPasswordHash&, UtcTime) override;

private:
    SqliteTransactionContext& context_;
    /// 查找用于口令验证的账户快照。字段名由内部入口选择，查找值通过参数绑定。
    Result<std::optional<PasswordSnapshot>> password(std::string_view field, std::string_view key);
    PasswordHashLimits limits_;
};
}  // namespace anof::infrastructure::sqlite
