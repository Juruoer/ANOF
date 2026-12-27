// 提供历史隐藏、删除时路径取证和浏览审计仓储。

#pragma once
#include <anof/application/ports/BrowseMetadataStore.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransactionContext.h>
namespace anof::infrastructure::sqlite {
/// 同一事务内只改变指定用户的历史可见性，不解除上传责任。
class SqliteUploadHistoryRepository final : public UploadHistoryRepository {
public:
    explicit SqliteUploadHistoryRepository(SqliteTransactionContext& c) : context_(c) {}
    /// 读取指定上传的个人隐藏状态。
    Result<UploadHistoryVisibility> visibility(UserId, UploadId) override;
    /// 为允许隐藏的记录保存可见性变更。
    Result<UploadHistoryVisibility> hide(UserId, UploadId, UtcTime) override;

private:
    SqliteTransactionContext& context_;
};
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
/// 在原业务事务中记录浏览相关操作。
class SqliteBrowseAuditRepository final : public BrowseAuditRepository {
public:
    explicit SqliteBrowseAuditRepository(SqliteTransactionContext& c) : context_(c) {}
    /// 按事件类别保存对应的浏览审计字段。
    Result<void> append(const UploadHistoryHiddenEvent&) override;

private:
    SqliteTransactionContext& context_;
};
}  // namespace anof::infrastructure::sqlite
