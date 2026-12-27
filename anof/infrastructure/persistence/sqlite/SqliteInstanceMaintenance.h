// 提供普通启动使用的持锁数据库核验入口。

#pragma once

#include <anof/application/ports/ContentStore.h>
#include <anof/application/ports/InstancePreparation.h>
#include <anof/domain/identity/Secrets.h>
#include <anof/infrastructure/persistence/sqlite/SqliteOptions.h>

#include <memory>

namespace anof::infrastructure::sqlite {

/// 提供存量口令读取上限和锁等待配置，不触发口令计算。
struct SqliteMaintenanceOptions {
    PasswordHashLimits passwordHashLimits{};
    SqliteOptions connection;
};

/// 创建用于明文或加密实例的启动校验器。每次验证都核对持锁实例和密钥绑定。
/// 调用方须保持内容保护对象存活至校验器销毁。
Result<std::unique_ptr<InstanceMaintenance>> makeSqliteInstanceMaintenance(const ContentProtection&, const SqliteMaintenanceOptions&);
/// 创建仅接受明文绑定的启动校验器。工厂不打开数据库，构造失败返回 InternalError。
/// verify 仅接受 Linux 实例锁提供者的活动 lease，检查已有格式和元数据。
/// 不创建实例、不升级 schema；返回前关闭全部维护连接和临时资源。
Result<std::unique_ptr<InstanceMaintenance>> makeSqliteInstanceMaintenance(const SqliteMaintenanceOptions& options);

}  // namespace anof::infrastructure::sqlite
