#pragma once
#include <anof/application/ports/InstanceInitialization.h>
#include <anof/infrastructure/persistence/sqlite/SqliteInstanceMaintenance.h>
#include <anof/infrastructure/persistence/sqlite/SqliteConnection.h>
#include <anof/infrastructure/system/internal/InstanceFiles.h>
namespace anof::infrastructure::sqlite::detail {
InitFailure maintenanceFailure(ErrorCode, InitStage);
Error maintenanceError(InitError);
InitResult<void> verifyInitializationFiles(const InstanceLease&, const InitializationIdentity&, bool creating);
struct InstanceDatabase {
    // 声明顺序保证 SQLite 先关闭；连接有 POSIX 锁时不能先关闭另一个主库 fd。
    system::detail::OwnedFd file;
    std::unique_ptr<SqliteConnection> connection;
    InitResult<void> close(const InstanceLease&, bool synchronize, InitStage);
};
// 校验实例绑定、内容账目和邀请密钥，返回同一条可用于后续事务的连接。
Result<std::unique_ptr<SqliteConnection>> openVerifiedContentConnection(
    const InstanceLease&, const ContentProtection&, const SqliteMaintenanceOptions&);
InitResult<std::unique_ptr<InstanceDatabase>> openVerifiedInstance(const InstanceLease&, const SqliteMaintenanceOptions&);
InitResult<std::unique_ptr<InstanceDatabase>> openInstanceDatabase(const InstanceLease&, SqliteOptions, bool create);
}  // namespace anof::infrastructure::sqlite::detail
