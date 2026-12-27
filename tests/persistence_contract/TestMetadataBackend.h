// 定义后端无关的元数据种子、连接和事务外观察接口。

#pragma once

#include <anof/application/ports/MetadataStore.h>

#include <array>
#include <memory>
#include <vector>

namespace anof::testing {

/// 为权限校验指定初始账户状态。
struct UserSeed {
    Principal principal;
    bool enabled = true;
};

/// 提供与初始账户对应的会话。
struct SessionSeed {
    SessionDigest digest;
    UserId userId;
    AuthEpoch authEpoch;
    UtcTime expiresAt;
    bool revoked = false;
};

/// 描述供测试节点引用的初始对象。
struct BlobSeed {
    BlobId id;
    ByteCount size;
    std::array<std::uint8_t, 32> sha256;
};

/// 仅测试种子/观察值：blobId 有值即文件；无值即目录。
/// trashed 表示该节点自身属于回收站条目，后代还须检查祖先。
struct NodeSeed {
    DirectorySnapshot metadata;
    std::optional<BlobId> blobId;
    bool trashed = false;
};

/// 提供额度及其已占用量。
struct QuotaSeed {
    QuotaScope scope;
    QuotaState state;
};

/// 聚合关联数据，便于不同后端从相同状态开始验证。
struct MetadataSeed {
    std::vector<UserSeed> users;
    std::vector<SessionSeed> sessions;
    std::vector<Space> spaces;
    std::vector<BlobSeed> blobs;
    std::vector<NodeSeed> nodes;
    std::vector<QuotaSeed> quotas;
};

/// 此接口不是生产 API。后端工厂创建独立的测试目录并负责 RAII 清理。
/// backend 必须比连接和事务活得更久；reset 仅在无连接时调用。
/// 每次 connect 返回独立 store，连接同一测试数据库，支持真实竞争测试。
/// read* 是提交后的观察接口：无活动写事务时调用，不读取未提交变更。
/// 迁移、fixture SQL 和物理路径均留在具体后端测试目录。
class TestMetadataBackend {
public:
    virtual ~TestMetadataBackend() = default;

    /// 用种子重新建立本场景的持久状态。
    virtual Result<void> reset(const MetadataSeed& seed) = 0;

    /// 打开独立连接以构造跨事务观察。
    virtual Result<std::unique_ptr<MetadataStore>> connect() = 0;

    /// 读取已持久化的节点状态。
    virtual Result<std::optional<NodeSeed>> readNode(NodeId id) = 0;

    /// 核对事务结束后的额度和占用。
    virtual Result<QuotaState> readQuota(const QuotaScope& scope) = 0;

    /// 核对与业务提交一起持久化的审计。
    virtual Result<std::vector<DirectoryCreatedEvent>> readAudit() = 0;
};

/// SQLite 会话在其 tests/ 中实现；共享测试不提供内存替代工厂。
std::unique_ptr<TestMetadataBackend> makeTestMetadataBackend();

}  // namespace anof::testing
