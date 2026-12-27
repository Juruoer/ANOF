// 声明文件操作前读取上传事实和校验维护动作的入口。

#pragma once
#include <anof/application/ports/InstancePreparation.h>
#include <anof/domain/maintenance/MaintenanceValues.h>
#include <anof/domain/transfer/Upload.h>
namespace anof::infrastructure::sqlite {
/// 对照执行回执和可选内容确认点核对上传状态与文件位置。
Result<void> validateMaintenanceUploadFacts(const Upload&, const ResumeUpload&, const MaintenanceActionEvidence&,
                                            const ContentCheckpoint* = nullptr);
/// 按持锁实例读取并返回独立的上传记录，文件操作前已结束读事务。
Result<Upload> readMaintenanceUpload(const InstanceLease&, UploadId);
}  // namespace anof::infrastructure::sqlite
