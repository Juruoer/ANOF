#pragma once
#include <anof/application/ports/ContentMaintenance.h>
#include <anof/infrastructure/persistence/sqlite/internal/OfflineContent.h>

namespace anof::infrastructure::storage::detail {
Result<void> verifyStoredContent(const MaintenanceContext&, int, const BackupContent&, const ContentProtection&, sqlite::detail::OfflineContent&);
Result<ContentObservation> checkContent(const MaintenanceContext&, const InstanceLease&, const ContentProtection&, const TransferFileKey&, const ContentCheckpoint&, InspectionMode, const TruncateUnconfirmedTail* = nullptr, const MaintenanceEvidenceBinding* = nullptr, ContentReader* = nullptr);
}  // namespace anof::infrastructure::storage::detail
