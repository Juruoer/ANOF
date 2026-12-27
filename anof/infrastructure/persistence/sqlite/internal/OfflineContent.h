// 供离线文件操作读取版本窗口，并在改变文件前复核动作意图。

#pragma once
#include <anof/domain/maintenance/MaintenanceValues.h>
#include <anof/infrastructure/persistence/sqlite/internal/ContentRows.h>
namespace anof::infrastructure::sqlite::detail {
/// 为离线文件检查读取持久确认点、块版本和修复意图。
/// 每次读取独立结束快照，文件线程只保留连接及自有窗口，不跨文件操作持有读事务。
class OfflineContent {
    std::unique_ptr<SqliteConnection> db_;
    bool active_ = false;

public:
    explicit OfflineContent(std::unique_ptr<SqliteConnection> db) : db_(std::move(db)) {}
    /// 按给定绑定打开离线数据库，区分普通实例、备份和已恢复副本。
    static Result<std::unique_ptr<OfflineContent>> open(const std::filesystem::path&, ContentBinding,
                                                        const BackupManifest* = nullptr, bool restored = false);
    /// 按文件位置及持久归属核对内容确认点。
    Result<ContentCheckpoint> checkpoint(const TransferFileKey&);
    /// 在独立读事务内取出指定范围的块版本。
    Result<VersionWindow> versions(ContentId, VersionRange);
    /// 隔离前复核数据库保存的动作与目标记录。
    Result<void> quarantineIntent(const QuarantineEntry&);
    /// 核对截尾意图，可附带既有动作证据复验已完成效果。
    Result<void> intent(const TruncateUnconfirmedTail&, const MaintenanceEvidenceBinding* = nullptr);
};
/// 从确认点和版本证据计算可重复验证的截尾后置条件。
Sha256 tailPostcondition(const TruncateUnconfirmedTail&);
}  // namespace anof::infrastructure::sqlite::detail
