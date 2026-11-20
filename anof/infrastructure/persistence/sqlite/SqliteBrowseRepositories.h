#pragma once
#include <anof/application/ports/BrowseMetadataStore.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransactionContext.h>
namespace anof::infrastructure::sqlite {
class SqliteUploadHistoryRepository final : public UploadHistoryRepository {
public:
    explicit SqliteUploadHistoryRepository(SqliteTransactionContext& c) : context_(c) {}
    Result<UploadHistoryVisibility> visibility(UserId, UploadId) override;
    Result<UploadHistoryVisibility> hide(UserId, UploadId, UtcTime) override;

private:
    SqliteTransactionContext& context_;
};
class SqliteTrashPathRepository final : public TrashPathRepository {
public:
    explicit SqliteTrashPathRepository(SqliteTransactionContext& c) : context_(c) {}
    Result<SpacePath> originalPath(TrashId) override;
    Result<std::optional<NodeDetails>> activeChild(SpaceId, NodeId, std::string_view) override;
    Result<void> insert(TrashId, const SpacePath&) override;

private:
    SqliteTransactionContext& context_;
};
class SqliteBrowseAuditRepository final : public BrowseAuditRepository {
public:
    explicit SqliteBrowseAuditRepository(SqliteTransactionContext& c) : context_(c) {}
    Result<void> append(const UploadHistoryHiddenEvent&) override;

private:
    SqliteTransactionContext& context_;
};
}  // namespace anof::infrastructure::sqlite
