// 分别提供维护、目录和传输端口需要的随机身份来源。

#pragma once
#include <anof/application/ports/DriveIdGenerator.h>
#include <anof/application/ports/MaintenanceIdGenerator.h>
#include <anof/application/ports/TransferIdGenerator.h>

#include <memory>
namespace anof::infrastructure::crypto {
/// 构造维护运行、动作及备份使用的生成器。
Result<std::unique_ptr<MaintenanceIdGenerator>> makeSodiumMaintenanceIdGenerator();
/// 构造分配回收站记录身份的生成器。
Result<std::unique_ptr<DriveIdGenerator>> makeSodiumDriveIdGenerator();
/// 构造分配上传与 Blob 身份的生成器。
Result<std::unique_ptr<TransferIdGenerator>> makeSodiumTransferIdGenerator();
}  // namespace anof::infrastructure::crypto
