// 集中保存元数据连接、口令读取预算和事务占用状态。

#pragma once

#include <anof/application/ports/DeletionListingStore.h>
#include <anof/infrastructure/persistence/sqlite/SqliteConnection.h>

namespace anof::infrastructure::sqlite::detail {
/// 用一条元数据连接为各业务端口创建写事务和只读快照。
/// 所有入口共用占用标记。在所属线程结束本次事务或快照后，才能开始下一次访问。
/// 仓储持有连接，必须比借出的事务和快照活得久。业务代码通过完成引导校验的公开工厂打开仓储。
class MetadataStoreImpl final : public DeletionListingStore {
public:
    MetadataStoreImpl(std::unique_ptr<SqliteConnection> connection, PasswordHashLimits limits)
        : connection_(std::move(connection)), limits_(limits) {}
    /// 启动基础业务写事务，失败时不移交仓储引用。
    Result<std::unique_ptr<MetadataTransaction>> beginWrite() override;
    /// 创建基础快照，在快照结束前占用连接。
    Result<std::unique_ptr<MetadataReadSnapshot>> beginRead() override;
    /// 在一次写入中组合上传、对象和账本操作。
    Result<std::unique_ptr<TransferTransaction>> beginTransferWrite() override;
    /// 取得同一视图下的传输状态及计量。
    Result<std::unique_ptr<TransferReadSnapshot>> beginTransferRead() override;

    /// 启动含目录成员及回收站操作的事务。
    Result<std::unique_ptr<DriveTransaction>> beginDriveWrite() override;
    /// 在同一视图读取节点、子树和引用。
    Result<std::unique_ptr<DriveReadSnapshot>> beginDriveRead() override;

    /// 在目录事务中附加历史可见性及路径证据写入。
    Result<std::unique_ptr<BrowseTransaction>> beginBrowseWrite() override;
    /// 创建含列表与历史可见性的只读快照。
    Result<std::unique_ptr<BrowseReadSnapshot>> beginBrowseRead() override;

    /// 从同一连接读取注销管理列表及任务状态。
    Result<std::unique_ptr<DeletionListingSnapshot>> beginDeletionListingRead() override;
    /// 为注销推进读取任务和账户当前责任。
    Result<std::unique_ptr<AccountDeletionReadSnapshot>> beginDeletionRead() override;
    /// 在同一事务处理注销状态、资源清理与审计。
    Result<std::unique_ptr<AccountDeletionTransaction>> beginDeletionWrite() override;

private:
    std::unique_ptr<SqliteConnection> connection_;
    PasswordHashLimits limits_;
    bool active_ = false;
};
}  // namespace anof::infrastructure::sqlite::detail
