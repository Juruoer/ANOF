// 汇集浏览模块引用的初始化格式标识。

#pragma once
#include <anof/domain/instance/InstanceFormat.h>

namespace anof {
/// 数据库和实例版本与 InitializationIdentity 共用同一来源。
struct BrowseInitializationContract {
    static constexpr std::int64_t schemaVersion = kInstanceSchemaVersion;
    static constexpr std::int64_t formatVersion = kInstanceFormatVersion;
    static constexpr std::int64_t backupFormatVersion = kContentBackupFormat;
};
}  // namespace anof
