#pragma once

#include <anof/application/ports/AccountDeletionStore.h>

#include <cstddef>

namespace anof::testing {
// 工厂创建私有、已初始化的同版本实例。成员已启用且拥有空私有根、贡献额度和活跃会话。
struct DeletionFixtureAccounts {
    UserId administrator;
    UserProfile member;
    SpaceId privateSpace;
    SessionCredential memberSession;
    UtcTime now;  // 会话在此刻有效。
};
struct DeletionAuditCounts {
    std::size_t accepted;
    std::size_t completed;
};
class TestAccountDeletionBackend {
public:
    virtual ~TestAccountDeletionBackend() = default;
    virtual const DeletionFixtureAccounts& accounts() const = 0;
    virtual Result<std::unique_ptr<AccountDeletionStore>> connect() = 0;
    // 从独立读连接观察已提交审计，按旧用户 ID 与原受理请求 ID 筛选。
    virtual Result<DeletionAuditCounts> auditCounts(UserId target, RequestId request) = 0;
};
std::unique_ptr<TestAccountDeletionBackend> makeTestAccountDeletionBackend();
}  // namespace anof::testing
