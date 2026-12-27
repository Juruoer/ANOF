// 提供注销契约所需的账户、独立连接和审计观察入口。

#pragma once

#include <anof/application/ports/AccountDeletionStore.h>

#include <cstddef>

namespace anof::testing {
/// 工厂创建私有、已初始化的同版本实例。成员已启用且拥有空私有根、贡献额度和活跃会话。
struct DeletionFixtureAccounts {
    UserId administrator;
    UserProfile member;
    SpaceId privateSpace;
    SessionCredential memberSession;
    UtcTime now;  // 会话在此刻有效。
};

/// 按事件统计注销审计，用于识别重试造成的重复记录。
struct DeletionAuditCounts {
    std::size_t accepted;
    std::size_t completed;
};

/// 为注销契约提供可重连的存储和独立审计视图。
class TestAccountDeletionBackend {
public:
    virtual ~TestAccountDeletionBackend() = default;

    /// 提供用于受理和复查注销的测试账户。
    virtual const DeletionFixtureAccounts& accounts() const = 0;

    /// 打开指向同一组持久数据的新连接。
    virtual Result<std::unique_ptr<AccountDeletionStore>> connect() = 0;

    /// 从独立读连接观察已提交审计，按旧用户 ID 与原受理请求 ID 筛选。
    virtual Result<DeletionAuditCounts> auditCounts(UserId target, RequestId request) = 0;
};

/// 创建隔离的注销契约环境。
std::unique_ptr<TestAccountDeletionBackend> makeTestAccountDeletionBackend();
}  // namespace anof::testing
