// 为上传事务契约提供初始资源、独立连接及审计查询。

#pragma once
#include <anof/application/ports/TransferMetadataStore.h>
#include <tests/persistence_contract/TestMetadataBackend.h>

namespace anof::testing {
/// 声明上传登记所依赖的初始资源。
struct TransferSeed {
    MetadataSeed metadata;
    StorageSnapshot storage;
    std::vector<Upload> uploads;
};

/// 真实临时数据库工厂；不以 mock 宣称事务/约束通过。
/// reset 仅在无连接时使用；backend 最后析构并清理其私有目录。
class TestTransferBackend {
public:
    virtual ~TestTransferBackend() = default;

    /// 重新准备传输契约数据。
    virtual Result<void> reset(const TransferSeed&) = 0;

    /// 打开同一持久化环境的独立连接。
    virtual Result<std::unique_ptr<TransferMetadataStore>> connect() = 0;

    /// 读取事务完成后可见的传输审计。
    virtual Result<std::vector<TransferEvent>> readTransferAudit() = 0;
};

/// 创建隔离的传输契约环境。
std::unique_ptr<TestTransferBackend> makeTestTransferBackend();
}  // namespace anof::testing
