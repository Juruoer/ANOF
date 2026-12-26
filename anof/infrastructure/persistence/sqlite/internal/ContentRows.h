#pragma once
#include <anof/infrastructure/persistence/sqlite/SqliteContent.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransactionContext.h>
namespace anof::infrastructure::sqlite {
namespace detail {
Result<std::unique_ptr<SqliteConnection>> openContentConnection(const InstanceLease&, const ContentProtection&, SqliteOptions, SqliteOpenMode);
bool matchesContent(const InstanceLease&, const ContentProtection&);
Result<void> insertBinding(SqliteTransactionContext&, ContentBinding);
Result<void> verifyContentRows(SqliteTransactionContext&);
class ContentRows {
public:
    explicit ContentRows(SqliteTransactionContext& context) : ctx_(context) {}
    Result<ContentBinding> contentBinding();
    Result<ContentCheckpoint> checkpoint(UploadId);
    Result<ContentCheckpoint> checkpoint(BlobId);
    Result<VersionWindow> versions(ContentId, VersionRange);
    Result<ByteCount> unwrittenPhysicalBytes();
    Result<void> registerContent(UploadId, const ContentDescriptor&);
    Result<void> confirmPatch(UploadId, const ContentPatch&);
    Result<void> confirmSeal(UploadId, UploadGeneration, const Sha256&);
    Result<void> publishContent(UploadId, UploadGeneration, BlobId);
    Result<void> releaseContent(UploadId, UploadGeneration);
    Result<void> releaseContent(BlobId);

private:
    SqliteTransactionContext& ctx_;
};
}  // namespace detail
}  // namespace anof::infrastructure::sqlite
