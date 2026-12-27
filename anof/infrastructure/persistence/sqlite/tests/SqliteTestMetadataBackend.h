// 提供隔离临时库及独立读取持久结果的测试后端。

#pragma once

#include <tests/persistence_contract/TestMetadataBackend.h>

#include <filesystem>

namespace anof::infrastructure::sqlite::testing {

/// 为元数据契约装载测试种子、打开连接并独立读取持久结果。
/// 重置时不能有打开的连接，读取结果时须先结束写事务。
class SqliteTestMetadataBackend final : public anof::testing::TestMetadataBackend {
public:
    SqliteTestMetadataBackend();
    ~SqliteTestMetadataBackend() override;
    SqliteTestMetadataBackend(const SqliteTestMetadataBackend&) = delete;
    SqliteTestMetadataBackend& operator=(const SqliteTestMetadataBackend&) = delete;
    /// 重新建立隔离库，在一次装载中写入相互关联的种子。
    Result<void> reset(const anof::testing::MetadataSeed& seed) override;
    /// 基于当前夹具打开独立元数据连接。
    Result<std::unique_ptr<MetadataStore>> connect() override;
    /// 独立读取节点及其存储状态，核对业务提交结果。
    Result<std::optional<anof::testing::NodeSeed>> readNode(NodeId id) override;
    /// 直接按额度归属读取持久用量。
    Result<QuotaState> readQuota(const QuotaScope& scope) override;
    /// 从独立连接按写入顺序读取新建目录事件。
    Result<std::vector<DirectoryCreatedEvent>> readAudit() override;
    /// 返回临时数据库路径，仅供独占夹具的专项测试注入故障。
    std::filesystem::path databasePath() const;

private:
    std::filesystem::path directory_;
};

}  // namespace anof::infrastructure::sqlite::testing
