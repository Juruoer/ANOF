// 为目录共享契约提供独立连接和审计观察入口。

#pragma once
#include <tests/persistence_contract/TestDriveBackend.h>

#include <filesystem>
namespace anof::infrastructure::sqlite::testing {
/// 为目录契约装载临时库，提供独立连接和持久审计读取。重置前须释放所有业务连接。
class SqliteTestDriveBackend final : public anof::testing::TestDriveBackend {
public:
    SqliteTestDriveBackend();
    ~SqliteTestDriveBackend() override;
    /// 按完整种子装载成员、对象与原路径，拒绝用当前树替代缺失路径。
    Result<void> reset(const anof::testing::DriveSeed&) override;
    /// 返回独立连接供写入或检查并发可见性。
    Result<std::unique_ptr<DriveMetadataStore>> connect() override;
    /// 从数据库按序解码目录事件，包括复制的来源和新根。
    Result<std::vector<DriveEvent>> readDriveAudit() override;
    /// 返回目录契约临时库的路径，供夹具在独占时检查数据库现场。
    std::filesystem::path databasePath() const { return root_ / "db"; }

private:
    std::filesystem::path root_;
};
}  // namespace anof::infrastructure::sqlite::testing
