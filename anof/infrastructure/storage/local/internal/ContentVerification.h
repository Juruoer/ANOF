// 在离线检查和备份树中把内容认证与数据库版本证据关联起来。

#pragma once
#include <anof/application/ports/ContentMaintenance.h>
#include <anof/infrastructure/persistence/sqlite/internal/OfflineContent.h>

namespace anof::infrastructure::storage::detail {
/// 检查存储布局，按规范化库中的版本认证加密内容并校验原文。调用方须先核对物理文件摘要。
Result<void> verifyStoredContent(const MaintenanceContext&, int, const BackupContent&, const ContentProtection&,
                                 sqlite::detail::OfflineContent&);
/// 按指定模式检查内容，提供截尾动作时还需核对意图并执行或确认修复效果。
Result<ContentObservation> checkContent(const MaintenanceContext&, const InstanceLease&, const ContentProtection&,
                                        const TransferFileKey&, const ContentCheckpoint&, InspectionMode,
                                        const TruncateUnconfirmedTail* = nullptr,
                                        const MaintenanceEvidenceBinding* = nullptr, ContentReader* = nullptr);
}  // namespace anof::infrastructure::storage::detail
