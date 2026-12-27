// 协调节点修改、子树复制、移入回收站与永久删除。

#pragma once
#include <anof/application/drive/DriveCommands.h>
#include <anof/application/ports/DriveIdGenerator.h>
#include <anof/application/ports/DriveMetadataStore.h>
#include <anof/application/ports/NodeIdGenerator.h>
namespace anof {
/// 执行节点改名、移动、复制、移入回收站和永久删除。目录复制会同时处理子树。
/// 元数据线程在同一短事务内完成单项授权、修改、计费和审计，不在事务内操作磁盘文件。
class DriveService {
public:
    DriveService(DriveMetadataStore& store, Clock& clock, NodeIdGenerator& nodes, DriveIdGenerator& ids)
        : store_(store), clock_(clock), nodes_(nodes), ids_(ids) {}

    /// 按节点版本移动或重命名，未指定的部分保持原值。
    Result<NodeDetails> execute(const RequestContext&, const UpdateNodeCommand&, const Principal* batchActor = nullptr);

    /// 将源文件或整棵目录树复制到目标空间的指定位置。
    Result<NodeDetails> execute(const RequestContext&, const CopyNodeCommand&);

    /// 按节点版本移入回收站。
    Result<TrashView> execute(const RequestContext&, const TrashNodeCommand&, const Principal* batchActor = nullptr);

    /// 按回收记录版本永久清除子树。
    Result<void> execute(const RequestContext&, const PurgeTrashCommand&, const Principal* batchActor = nullptr);

private:
    DriveMetadataStore& store_;
    Clock& clock_;
    NodeIdGenerator& nodes_;
    DriveIdGenerator& ids_;
};
}  // namespace anof
