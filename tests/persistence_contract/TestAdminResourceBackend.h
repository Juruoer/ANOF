#pragma once

#include <anof/application/ports/MetadataStore.h>

#include <vector>

namespace anof::testing {
// 每次创建独立测试库，已有一个管理员和一行有效设置，默认配额审计为空。
// 每次 connect 产生独立连接。除故障注入外，观察和离线更新均在关闭所有连接后调用。
class TestAdminResourceBackend {
public:
    virtual ~TestAdminResourceBackend() = default;
    virtual std::unique_ptr<MetadataStore> connect() = 0;
    virtual UserId administrator() const = 0;
    virtual std::vector<IdentityEvent> quotaDefaultsAudit() = 0;
    virtual Result<void> setOfflineUserLimit(UserLimit) = 0;
    // 下一笔默认配额审计追加失败。不可让设置写入本身提前失败。
    virtual void failNextQuotaDefaultsAudit() = 0;
};
std::unique_ptr<TestAdminResourceBackend> makeTestAdminResourceBackend(Revision initialRevision = {});
}  // namespace anof::testing
