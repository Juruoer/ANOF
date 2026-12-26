#pragma once
#include <anof/application/ports/AuditRetention.h>
#include <anof/application/ports/ContentStore.h>
#include <anof/infrastructure/persistence/sqlite/SqliteOptions.h>
namespace anof::infrastructure::sqlite {
Result<std::unique_ptr<AuditRetention>> openSqliteAuditRetention(const InstanceLease&, const ContentProtection&, SqliteOptions = {});
Result<std::unique_ptr<AuditRetention>> openSqliteAuditRetention(const std::filesystem::path&, SqliteOptions = {});
}
