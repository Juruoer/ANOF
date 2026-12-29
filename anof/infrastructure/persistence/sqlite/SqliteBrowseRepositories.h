// 保存回收站原路径。

#pragma once
#include <anof/application/ports/BrowseMetadataStore.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransactionContext.h>
namespace anof::infrastructure::sqlite {
/// 删除时保存路径，恢复时按原路径逐段检查现有目录。
class SqliteTrashPathRepository final : public TrashPathRepository {
public:
    explicit SqliteTrashPathRepository(SqliteTransactionContext& c) : context_(c) {}
    /// 按回收站条目读取删除时保存的路径。
    Result<SpacePath> originalPath(TrashId) override;
    /// 查找当前父目录下的活动同名成员。
    Result<std::optional<NodeDetails>> activeChild(SpaceId, NodeId, std::string_view) override;
    /// 与回收站记录一起写入历史路径，不能用当前目录反推。
    Result<void> insert(TrashId, const SpacePath&) override;

private:
    SqliteTransactionContext& context_;
};
}  // namespace anof::infrastructure::sqlite
