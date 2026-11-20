#include <anof/domain/browse/Listing.h>
#include <anof/domain/drive/DirectoryPolicy.h>

namespace anof {
namespace {
Result<void> integer(const ListingKey& key, bool nullable = false, std::int64_t maximum = INT64_MAX,
                     std::int64_t minimum = 0) {
    if (nullable && std::holds_alternative<std::monostate>(key)) return {};
    const auto* number = std::get_if<std::int64_t>(&key);
    return number && *number >= minimum && *number <= maximum ? Result<void>{} : ErrorCode::InvalidArgument;
}
Result<void> name(const ListingKey& key) {
    const auto* text = std::get_if<std::string>(&key);
    return text && validateDirectoryName(*text) ? Result<void>{} : ErrorCode::InvalidArgument;
}
Result<void> time(const ListingKey& key, bool nullable = false) {
    return integer(key, nullable, INT64_MAX, INT64_MIN);
}
}  // namespace
Result<void> validateListingKey(NodeSort field, const ListingKey& key) {
    switch (field) {
        case NodeSort::Name: return name(key);
        case NodeSort::Kind: return integer(key, false, 1);
        case NodeSort::Size: return integer(key, true);
        case NodeSort::CreatedAt: case NodeSort::UpdatedAt: return time(key);
    }
    return ErrorCode::InvalidArgument;
}
Result<void> validateListingKey(TrashSort field, const ListingKey& key) {
    switch (field) {
        case TrashSort::Name: return name(key);
        case TrashSort::Kind: return integer(key, false, 1);
        case TrashSort::Size: return integer(key);
        case TrashSort::DeletedAt: case TrashSort::ExpiresAt: return time(key);
    }
    return ErrorCode::InvalidArgument;
}
Result<void> validateListingKey(UserSort field, const ListingKey& key) {
    const auto* text = std::get_if<std::string>(&key);
    switch (field) {
        case UserSort::Login: {
            if (!text) return ErrorCode::InvalidArgument;
            auto login = LoginName::parse(*text);
            return login && login.value().value() == *text ? Result<void>{} : ErrorCode::InvalidArgument;
        }
        case UserSort::DisplayName: return text && DisplayName::parse(*text) ? Result<void>{} : ErrorCode::InvalidArgument;
        case UserSort::Role: case UserSort::Status: return integer(key, false, 1);
        case UserSort::CreatedAt: return time(key);
    }
    return ErrorCode::InvalidArgument;
}
Result<void> validateListingKey(InviteSort field, const ListingKey& key) {
    switch (field) {
        case InviteSort::Status: return integer(key, false, 3);
        case InviteSort::UsedCount: case InviteSort::MaxUses: return integer(key);
        case InviteSort::CreatedAt: case InviteSort::ExpiresAt: return time(key);
        case InviteSort::RevokedAt: return time(key, true);
    }
    return ErrorCode::InvalidArgument;
}
Result<void> validateListingKey(UploadSort field, const ListingKey& key) {
    switch (field) {
        case UploadSort::Name: return name(key);
        case UploadSort::Size: return integer(key);
        case UploadSort::Status: return integer(key, false, 4);
        case UploadSort::CreatedAt: return time(key);
        case UploadSort::CompletedAt: return time(key, true);
    }
    return ErrorCode::InvalidArgument;
}
InviteStatusRank inviteStatusRank(const InviteInfo& invite, UtcTime asOf) noexcept {
    if (invite.revokedAt) return InviteStatusRank::Revoked;
    if (invite.expiresAt <= asOf) return InviteStatusRank::Expired;
    if (invite.usedCount.value() >= invite.maxUses.value()) return InviteStatusRank::Exhausted;
    return InviteStatusRank::Valid;
}
Result<UploadStatusRank> uploadStatusRank(UploadState state, bool hasTargetError) {
    switch (state) {
        case UploadState::Creating: case UploadState::Open: case UploadState::Verifying:
        case UploadState::Committing: return UploadStatusRank::Active;
        case UploadState::Ready: return hasTargetError ? UploadStatusRank::NeedsAttention : UploadStatusRank::Active;
        case UploadState::Completed: return UploadStatusRank::Completed;
        case UploadState::Failed: return UploadStatusRank::NeedsAttention;
        case UploadState::Cancelled: return UploadStatusRank::Cancelled;
        case UploadState::Expired: return UploadStatusRank::Expired;
    }
    return ErrorCode::InvalidArgument;
}
Result<std::int64_t> userRoleRank(UserRole role) {
    switch (role) {
        case UserRole::Administrator: return std::int64_t{ 0 };
        case UserRole::Member: return std::int64_t{ 1 };
    }
    return ErrorCode::InvalidArgument;
}
}  // namespace anof
