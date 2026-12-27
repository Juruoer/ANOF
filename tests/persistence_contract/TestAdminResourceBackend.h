// 提供管理员资源契约的账户、额度与审计故障控制。

#pragma once

#include <anof/application/ports/MetadataStore.h>

#include <vector>

namespace anof::testing {
/// 每次创建独立测试库，已有一个管理员和一行有效设置，默认配额审计为空。
/// 每次 connect 产生独立连接。除故障注入外，观察和离线更新均在关闭所有连接后调用。
class TestAdminResourceBackend {
public:
    virtual ~TestAdminResourceBackend() = default;

    /// 打开连接以独立观察已提交的资源设置。
    virtual std::unique_ptr<MetadataStore> connect() = 0;

    /// 提供具备资源管理权限的测试身份。
    virtual UserId administrator() const = 0;

    /// 读取默认额度变更的审计证据。
    virtual std::vector<IdentityEvent> quotaDefaultsAudit() = 0;

    /// 通过离线入口调整成员上限以测试共享修订号。
    virtual Result<void> setOfflineUserLimit(UserLimit) = 0;

    /// 下一笔默认配额审计追加失败。不可让设置写入本身提前失败。
    virtual void failNextQuotaDefaultsAudit() = 0;
};

/// 创建隔离的管理员资源契约环境。
std::unique_ptr<TestAdminResourceBackend> makeTestAdminResourceBackend(Revision initialRevision = {});
}  // namespace anof::testing
