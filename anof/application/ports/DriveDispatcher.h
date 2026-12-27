// 将文件树及回收站操作投递给元数据执行器。

#pragma once
#include <anof/application/drive/DriveCommands.h>
#include <anof/application/ports/TaskDispatcher.h>
namespace anof {
/// 异步提交节点修改、复制及回收站操作。命令持有自身数据，不借用 HTTP 缓冲区。
/// 在所属事件循环提交。同步拒绝时不回调，接纳后延后通知一次。
class DriveDispatcher {
public:
    virtual ~DriveDispatcher() = default;

    /// 按节点版本移动或重命名，未指定的部分保持原值。
    virtual TaskSubmission submit(RequestContext, UpdateNodeCommand, Completion<NodeDetails>) = 0;

    /// 将源文件或整棵目录树复制到目标空间的指定位置。
    virtual TaskSubmission submit(RequestContext, CopyNodeCommand, Completion<NodeDetails>) = 0;

    /// 按节点版本移入回收站。
    virtual TaskSubmission submit(RequestContext, TrashNodeCommand, Completion<TrashView>) = 0;

    /// 按回收记录版本永久清除子树。
    virtual TaskSubmission submit(RequestContext, PurgeTrashCommand, Completion<void>) = 0;
};
}  // namespace anof
