// 提供持锁实例及独立数据库的审计保留入口。

#pragma once
#include <anof/application/ports/AuditRetention.h>
#include <anof/application/ports/ContentStore.h>
#include <anof/infrastructure/persistence/sqlite/SqliteOptions.h>
namespace anof::infrastructure::sqlite {
/// 核对租约和内容绑定，使用独立的维护连接清理审计。
Result<std::unique_ptr<AuditRetention>> openSqliteAuditRetention(const InstanceLease&, const ContentProtection&, SqliteOptions = {});
/// 为指定数据库打开批量清理审计的独立连接。调用方另行保证实例访问条件。
Result<std::unique_ptr<AuditRetention>> openSqliteAuditRetention(const std::filesystem::path&, SqliteOptions = {});
}  // namespace anof::infrastructure::sqlite
