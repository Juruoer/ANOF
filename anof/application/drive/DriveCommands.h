// 定义文件树操作的目标、版本条件和返回结果。

#pragma once
#include <anof/application/RequestContext.h>
#include <anof/application/transfer/TransferCommands.h>
#include <anof/domain/drive/NodeAccounting.h>
#include <anof/domain/drive/SpacePath.h>
#include <anof/domain/drive/TreePolicy.h>

#include <variant>
namespace anof {
/// 物理账本ETag不绑定派生GC/节点计数；业务接线时在同一metadata快照读取。
struct DriveStorageView {
    StorageView storage;
    GcStatistics gc;
    NodeAccounting nodes;
};

/// 保留标签资源种类；仅应用在鉴权后解包为仓储的同类条件。
struct UpdateNodeCommand {
    NodeId id;
    DriveCondition condition;
    std::optional<NodeId> parent;
    std::optional<std::string> name;
};

/// 将源文件或整棵目录树复制到目标空间的指定位置。
struct CopyNodeCommand {
    NodeId id;
    DriveCondition condition;
    SpaceId space;
    NodeId parent;
    std::string name;
};

/// 按节点版本移入回收站。
struct TrashNodeCommand {
    NodeId id;
    DriveCondition condition;
};

/// 按回收记录版本永久清除子树。
struct PurgeTrashCommand {
    TrashId id;
    DriveCondition condition;
};

/// 返回回收记录和移除前的原路径。
struct TrashView {
    InstanceId instanceId;
    TrashEntry entry;
    SpacePath originalPath;
};

/// 鉴权后检查移动或重命名的参数与节点条件，版本仍须与实际节点核对。
Result<void> validateDriveCommand(const UpdateNodeCommand&);

/// 鉴权后检查复制请求的源标识和新名称，不能由接入层提前判定版本。
Result<void> validateDriveCommand(const CopyNodeCommand&);
}  // namespace anof
