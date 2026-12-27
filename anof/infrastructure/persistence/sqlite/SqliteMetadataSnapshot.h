// 构造备份导出、校验与恢复暂存库使用的适配器。

#pragma once
#include <anof/application/ports/ContentStore.h>
#include <anof/application/ports/MetadataSnapshot.h>
#include <anof/domain/identity/Secrets.h>
namespace anof::infrastructure::sqlite {
/// 构造带内容保护的备份与恢复适配器，调用方保持密钥存活。
Result<std::unique_ptr<MetadataSnapshot>> makeSqliteMetadataSnapshot(const ContentProtection&, PasswordHashLimits);
/// 创建未绑定保护对象的快照适配器。导出、规范化、校验和恢复都需要显式保护对象才能成功。
Result<std::unique_ptr<MetadataSnapshot>> makeSqliteMetadataSnapshot(PasswordHashLimits);
}  // namespace anof::infrastructure::sqlite
