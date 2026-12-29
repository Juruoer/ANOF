// 约定分享契约所需的隔离实例、树、密钥和独立连接。
#pragma once
#include <anof/application/ports/MetadataStore.h>
#include <anof/application/ports/ShareProtection.h>
#include <anof/domain/sharing/Share.h>

namespace anof::testing {
/// 工厂建立新格式实例。后端须比借出的保护对象和所有连接活得更久。
class TestShareBackend {
public:
    virtual ~TestShareBackend() = default;
    /// 准备已启用的所有者、私人根及其下的空目录，返回不可通过分享访问的空间根。
    virtual Result<NodeId> reset(UserId, NodeId directory, UtcTime) = 0;
    /// 每次打开同一数据库的新连接。
    virtual Result<std::unique_ptr<MetadataStore>> connect() = 0;
    /// 借用与该实例匹配的真实凭据适配器。
    virtual const ShareProtection& protection() const = 0;
    /// 在其他事务已结束时，从独立连接改变所有者状态，模拟两次请求之间权限变化。
    virtual Result<void> setOwnerEnabled(bool) = 0;
};
/// 由具体数据库测试提供工厂，禁止用内存替身代替恢复及事务检查。
std::unique_ptr<TestShareBackend> makeTestShareBackend();
}  // namespace anof::testing
