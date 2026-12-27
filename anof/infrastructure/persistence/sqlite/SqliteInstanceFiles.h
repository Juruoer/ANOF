// 衔接 Linux 实例租约、初始化阶段与 SQLite 连接寿命。

#pragma once
#include <anof/application/ports/InstanceInitialization.h>
#include <anof/infrastructure/persistence/sqlite/SqliteConnection.h>
#include <anof/infrastructure/persistence/sqlite/SqliteInstanceMaintenance.h>
#include <anof/infrastructure/system/internal/InstanceFiles.h>
namespace anof::infrastructure::sqlite::detail {
/// 将基础设施失败映射到指定初始化阶段。
InitFailure maintenanceFailure(ErrorCode, InitStage);
/// 将引导错误转换为启动入口可报告的错误。
Error maintenanceError(InitError);
/// 按创建或续作模式验证待完成身份及相关文件状态。
InitResult<void> verifyInitializationFiles(const InstanceLease&, const InitializationIdentity&, bool creating);
/// 用原始文件描述符固定本次访问的主库身份。
/// 连接和描述符须在实例锁内使用，先关闭数据库连接再释放原始描述符。
struct InstanceDatabase {
    // 声明顺序保证 SQLite 先关闭；连接有 POSIX 锁时不能先关闭另一个主库 fd。
    system::detail::OwnedFd file;
    std::unique_ptr<SqliteConnection> connection;
    /// 关闭连接并按需同步，调用期间仍须持有原实例锁。
    InitResult<void> close(const InstanceLease&, bool synchronize, InitStage);
};
/// 校验实例绑定、内容账目和邀请密钥，返回同一条可用于后续事务的连接。
Result<std::unique_ptr<SqliteConnection>> openVerifiedContentConnection(
    const InstanceLease&, const ContentProtection&, const SqliteMaintenanceOptions&);
/// 验证明文实例并保留同一连接供离线操作使用。
InitResult<std::unique_ptr<InstanceDatabase>> openVerifiedInstance(const InstanceLease&, const SqliteMaintenanceOptions&);
/// 在租约目录打开主库，仅创建分支允许独占建库。
InitResult<std::unique_ptr<InstanceDatabase>> openInstanceDatabase(const InstanceLease&, SqliteOptions, bool create);
}  // namespace anof::infrastructure::sqlite::detail
