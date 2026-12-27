// 提供离线维护运行及动作记录的读写会话入口。

#pragma once
#include <anof/application/ports/ContentStore.h>
#include <anof/application/ports/MetadataRepair.h>
namespace anof::infrastructure::sqlite {
/// 构造借用保护对象的修复入口，打开会话时复核实例绑定。
Result<std::unique_ptr<MetadataRepair>> makeSqliteMetadataRepair(const ContentProtection&);
/// 构造未提供内容密钥的修复入口，不代替加密实例校验。
Result<std::unique_ptr<MetadataRepair>> makeSqliteMetadataRepair();
}  // namespace anof::infrastructure::sqlite
