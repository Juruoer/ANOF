// 为启动对账和到期上传历史清理提供独立入口。

#pragma once
#include <anof/application/ports/TransferMetadataStore.h>
namespace anof {
/// 启动期只读对账，不修正计量、不推测丢失对象；调用期间实例尚未接纳请求。
Result<void> auditTransferMetadata(TransferMetadataStore&, UtcTime);

/// 两类到期数据共享删除预算。巡检成功后交换优先级，登记遇限时优先清业务记录。
enum class PruneOrder { RecordsFirst,
                        EvidenceFirst };

/// 有界终态保留清理，物理清理未确认者永不删除。
Result<void> forgetTerminalUploads(TransferMetadataStore&, UtcTime, PageSize, std::optional<UserId> = {},
                                   PruneOrder = PruneOrder::RecordsFirst);
}  // namespace anof
