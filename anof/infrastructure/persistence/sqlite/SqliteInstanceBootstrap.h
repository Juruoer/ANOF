// 提供持锁初始化与完成性复核使用的数据库引导器。

#pragma once

#include <anof/application/ports/InstanceInitialization.h>
#include <anof/infrastructure/persistence/sqlite/SqliteOptions.h>

#include <memory>

namespace anof::infrastructure::sqlite {

/// 限制引导时可接受的口令编码成本与数据库锁等待时间。
struct SqliteBootstrapOptions {
    // 显式持久化编码读取预算；不执行密码哈希，不能用无限上限代替验证。
    PasswordHashLimits passwordHashLimits{};
    SqliteOptions connection;
};

/// 构造按初始化身份写入内容绑定的引导器，调用时才访问实例。
InitResult<std::unique_ptr<InstanceBootstrap>> makeSqliteContentBootstrap(const SqliteBootstrapOptions& options);
/// 创建负责初始元数据写入和完成性复核的引导器。工厂不建库，无效选项返回 InvalidInput/Validate。
InitResult<std::unique_ptr<InstanceBootstrap>> makeSqliteInstanceBootstrap(const SqliteBootstrapOptions& options);

}  // namespace anof::infrastructure::sqlite
