#pragma once
#include <anof/application/ports/BrowseMetadataStore.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransactionContext.h>
namespace anof::infrastructure::sqlite {
class SqliteListingReader final : public ListingReader {
public:
    SqliteListingReader(SqliteTransactionContext& c, PasswordHashLimits limits) : context_(c), limits_(limits) {}
    Result<Page<NodeDetails, ListingPosition<NodeId>>> children(const ChildrenListing&) override;
    Result<Page<NodeDetails, ListingPosition<NodeId>>> search(const SearchListing&) override;
    Result<Page<TrashEntry, ListingPosition<TrashId>>> trash(const TrashListing&) override;
    Result<Page<UserProfile, ListingPosition<UserId>>> users(const UserListing&) override;
    Result<Page<InviteInfo, ListingPosition<InviteId>>> invites(const InviteListing&) override;
    Result<Page<Upload, ListingPosition<UploadId>>> uploads(const UploadListing&) override;

private:
    SqliteTransactionContext& context_;
    PasswordHashLimits limits_;
};
}  // namespace anof::infrastructure::sqlite
