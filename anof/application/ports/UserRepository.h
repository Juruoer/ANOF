// 区分账户展示与验密读取，提供账户创建和资料、状态、密码的条件修改。

#pragma once

#include <anof/core/Page.h>
#include <anof/domain/identity/User.h>

#include <optional>

namespace anof {
/// 在同一快照中分别读取账户资料和敏感的密码快照。
class UserReader {
public:
    virtual ~UserReader() = default;

    /// 按稳定标识查询账户资料，未找到时返回空值。
    virtual Result<std::optional<UserProfile>> find(UserId) = 0;

    /// 包含管理员和禁用账户；按 UserId 升序、严格晚于 after，最多 size 项。
    /// 仅仍有后续项时 next 为本页末项位置；返回自有资料，不含密码快照。
    /// 调用方在同一快照或事务内授权；不提供跨页快照保证。
    virtual Result<Page<UserProfile, UserListPosition>> list(
        PageSize size, std::optional<UserListPosition> after) = 0;

    /// 按登录名取得验密快照，耗时验密须在事务外执行。
    virtual Result<std::optional<PasswordSnapshot>> findPassword(LoginName) = 0;

    /// 按已知身份取得验密快照，避免重新按登录名解析账户。
    virtual Result<std::optional<PasswordSnapshot>> findPasswordById(UserId) = 0;

    /// 读取实例账户计数，新增前须在写事务内复核。
    virtual Result<UserCount> countUsers() = 0;
};

/// 所有方法借用所属事务；唯一性、条件版本与身份复验不能跨事务拆开。
/// 更新方法的UtcTime为原始观测值：适配器在同一事务按nondecreasingEventTime(now, createdAt,
/// updatedAt)持久化并返回更新时间。无操作不得改时间/revision；条件失败不得写入。
/// 新用户createdAt==updatedAt；此规则不改变Session/Invite到期判断。
class UserRepository : public UserReader {
public:
    /// 插入已准备的账户，空间和额度初始化由调用方一起提交。
    virtual Result<void> insert(const NewUser&) = 0;

    /// 仅当版本匹配时更改显示名并返回更新后的资料。
    virtual Result<UserProfile> setDisplayName(UserId, Revision expected, DisplayName, UtcTime) = 0;

    /// 按版本切换账户状态，会话及相关任务由调用方协调处理。
    virtual Result<UserProfile> setEnabled(UserId, Revision expected, bool enabled, UtcTime) = 0;

    /// 核对验密依据的版本后写入新密码摘要。
    virtual Result<UserProfile> replacePassword(UserId, const PasswordExpectation&, const EncodedPasswordHash&, UtcTime) = 0;
};
}  // namespace anof
