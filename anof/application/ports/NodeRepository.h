// 提供活动父路径、名称冲突及子项查询，并写入目录及其版本变化。

#pragma once

#include <anof/core/Result.h>
#include <anof/domain/drive/NodeDetails.h>

#include <string>

namespace anof {
/// 从当前快照读取节点及其父路径，权限由用例核实。
class NodeReader {
public:
    virtual ~NodeReader() = default;

    /// 路径必须同空间、活动、无隐藏回收站祖先；长度最多129；目标是文件为 ParentNotDirectory。
    virtual Result<DirectoryPath> findActiveDirectoryPath(SpaceId, NodeId parent) = 0;

    /// 按稳定节点标识读取，结果不能代替可见性检查。
    virtual Result<std::optional<NodeDetails>> find(NodeId) = 0;

    /// 判断目标名称是否已被活动节点占用。
    /// 调用者先在同一快照授权并校验父路径和名称。按同空间、同父、未回收、名称字节完全相等查找。
    /// 文件与目录都占名，未发布的上传不占名。查询失败必须传播错误。
    virtual Result<bool> activeNameExists(SpaceId, NodeId parent, const std::string& name) = 0;

    /// 按稳定顺序分批读取目录的直接子节点。
    /// 调用者在同一快照先授权和检查父路径；按 UTF-8 名称字节、ID 有界 seek。
    virtual Result<Page<NodeDetails, ChildPosition>> listChildren(SpaceId, NodeId parent, PageSize,
                                                                  std::optional<ChildPosition> after) = 0;
};

/// 在空间初始化或目录变更事务内写入节点。
class NodeRepository : public NodeReader {
public:
    /// 插入空间入口目录，调用方负责同时建立空间。
    virtual Result<void> insertRoot(const RootDirectory&) = 0;

    /// 登记子目录并关联父节点，相关额度由当前事务共同维护。
    virtual Result<DirectorySnapshot> insertDirectory(const NewDirectory&) = 0;

    /// 同事务按nondecreasingEventTime(now, createdAt, updatedAt)更新；revision仍精确+1，时间可相等。
    virtual Result<Revision> advanceRevision(NodeId, Revision expected, UtcTime) = 0;
};
}  // namespace anof
