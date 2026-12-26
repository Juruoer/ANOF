#pragma once
#include <anof/domain/maintenance/MaintenanceValues.h>
#include <anof/infrastructure/persistence/sqlite/internal/ContentRows.h>
namespace anof::infrastructure::sqlite::detail {
// 每次读取独立结束快照，文件线程只保留连接及自有窗口。
class OfflineContent {
    std::unique_ptr<SqliteConnection> db_;
    bool active_ = false;

public:
    explicit OfflineContent(std::unique_ptr<SqliteConnection> db) : db_(std::move(db)) {}
    static Result<std::unique_ptr<OfflineContent>> open(const std::filesystem::path&, ContentBinding, const BackupManifest* = nullptr, bool restored = false);
    Result<ContentCheckpoint> checkpoint(const TransferFileKey&);
    Result<VersionWindow> versions(ContentId, VersionRange);
    Result<void> quarantineIntent(const QuarantineEntry&);
    Result<void> intent(const TruncateUnconfirmedTail&, const MaintenanceEvidenceBinding* = nullptr);
};
Sha256 tailPostcondition(const TruncateUnconfirmedTail&);
}  // namespace anof::infrastructure::sqlite::detail
