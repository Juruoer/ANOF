#pragma once
#include <anof/application/ports/ContentMaintenance.h>
namespace anof::infrastructure::system::maintenance {
inline constexpr auto backupVersion = kContentBackupFormat;
inline constexpr auto schemaVersion = kContentSchemaVersion;
inline constexpr auto instanceVersion = kContentInstanceFormat;
/// 写入或读取备份前核对实例、数据库和清单格式。
inline Result<void> checkManifest(const BackupManifest& m, const ContentIndexValidator* index = nullptr) {
    if (m.schemaVersion != schemaVersion || m.formatVersion != instanceVersion || m.backupFormat != backupVersion) return ErrorCode::IntegrityError;
    return index ? index->finish(m) : validateContentManifest(m);
}
}  // namespace anof::infrastructure::system::maintenance
