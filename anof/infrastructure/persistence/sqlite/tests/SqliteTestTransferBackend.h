// 为上传、对象与物理计量契约提供真实数据库。

#pragma once
#include <tests/persistence_contract/TestTransferBackend.h>

#include <filesystem>
namespace anof::infrastructure::sqlite::testing {
/// 为每组传输契约保留独立数据库，重置前应释放所有连接。
class SqliteTestTransferBackend final : public anof::testing::TestTransferBackend {
public:
    SqliteTestTransferBackend();
    ~SqliteTestTransferBackend() override;
    /// 统一装载上传、对象、明文归属与物理账目。
    Result<void> reset(const anof::testing::TransferSeed&) override;
    /// 打开独立仓储，使竞争写入和重新读取使用不同连接。
    Result<std::unique_ptr<TransferMetadataStore>> connect() override;
    /// 按持久顺序解码传输事件，供提交后核对。
    Result<std::vector<TransferEvent>> readTransferAudit() override;
    /// 返回传输契约临时库的路径，供夹具在独占时注入故障。
    std::filesystem::path databasePath() const { return root_ / "db"; }

private:
    std::filesystem::path root_;
};
}  // namespace anof::infrastructure::sqlite::testing
