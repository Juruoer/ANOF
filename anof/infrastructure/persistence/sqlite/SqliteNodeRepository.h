// 提供节点定位、路径核对与有版本约束的目录变更。

#pragma once

#include <anof/application/ports/TransferMetadataStore.h>
#include <anof/domain/drive/Space.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransactionContext.h>

namespace anof::infrastructure::sqlite {

/// 查询活动节点和路径，在所属事务内插入节点或推进目录版本。
/// 同名查询不会预留名称，真正写入时仍须满足活动名称唯一性。空间授权由调用方另行检查。
class SqliteNodeRepository final : public FileNodeRepository {
public:
    explicit SqliteNodeRepository(SqliteTransactionContext& context) : context_(context) {}
    /// 精确检查活动同名项，不预留名称，也不排斥后续并发登记。
    Result<bool> activeNameExists(SpaceId, NodeId parent, const std::string& name) override;
    /// 按身份查节点资料，不能替代调用方的空间授权。
    Result<std::optional<NodeDetails>> find(NodeId) override;
    /// 按稳定位置遍历直接子项，供内部目录操作使用。
    Result<Page<NodeDetails, ChildPosition>> listChildren(SpaceId, NodeId, PageSize, std::optional<ChildPosition>) override;
    /// 将文件节点与已有对象关联，计量由外层事务一并处理。
    Result<NodeDetails> insertFile(const NewFile&) override;
    /// 引导空间时写入无父节点的根目录。
    Result<void> insertRoot(const RootDirectory&) override;
    /// 逐级核对活动祖先，返回根到目标的路径。
    Result<DirectoryPath> findActiveDirectoryPath(SpaceId spaceId, NodeId parentId) override;
    /// 检查父目录和同名冲突后写入新目录。
    Result<DirectorySnapshot> insertDirectory(const NewDirectory& directory) override;
    /// 只按预期版本推进，保留更新时间的顺序约束。
    Result<Revision> advanceRevision(NodeId id, Revision expected, UtcTime now) override;

private:
    /// 沿父链有界回溯，在报告末项类型之前核对祖先可见性。
    Result<DirectoryPath> readPath(const Space& space, NodeId parentId);
    SqliteTransactionContext& context_;
};

}  // namespace anof::infrastructure::sqlite
