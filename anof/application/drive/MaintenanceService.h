// 为后台清理提供回收站到期处理及内容回收的元数据操作。

#pragma once
#include <anof/application/ports/DriveMetadataStore.h>
namespace anof {
/// 为后台清理选出到期回收项和待回收的内容对象，并记录对象删除进度。
/// 仅供可信协调器使用。每次调用至多开启一个短事务，协调器在事务之间执行磁盘操作。
class MaintenanceService {
public:
    MaintenanceService(DriveMetadataStore& store, Clock& clock) : store_(store), clock_(clock) {}

    /// 按预期版本复查回收期限并清除到期子树。
    Result<void> expire(TrashCondition, RequestId);

    /// 复核引用与宽限期，把可回收对象标为删除中。
    Result<BlobRecord> mark(BlobId, Revision, RequestId);

    /// 文件清理完成后删除相应记录并归还保留量。
    Result<void> finalize(BlobId, Revision, RequestId);

private:
    DriveMetadataStore& store_;
    Clock& clock_;
};
}  // namespace anof
