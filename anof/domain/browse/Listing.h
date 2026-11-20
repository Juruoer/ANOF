#pragma once

#include <anof/core/Page.h>
#include <anof/domain/identity/Invite.h>
#include <anof/domain/identity/User.h>
#include <anof/domain/transfer/Upload.h>

#include <variant>

namespace anof {
enum class SortDirection { Ascending, Descending };
enum class NodeSort { Name, Kind, Size, CreatedAt, UpdatedAt };
enum class TrashSort { Name, Kind, Size, DeletedAt, ExpiresAt };
enum class UserSort { Login, DisplayName, Role, Status, CreatedAt };
enum class InviteSort { Status, UsedCount, MaxUses, CreatedAt, ExpiresAt, RevokedAt };
enum class UploadSort { Name, Size, Status, CreatedAt, CompletedAt };

template <typename Field>
struct ListingOrder {
    Field field;
    SortDirection direction;
};
inline constexpr ListingOrder<NodeSort> kNodeOrder{ NodeSort::Name, SortDirection::Ascending };
inline constexpr ListingOrder<TrashSort> kTrashOrder{ TrashSort::DeletedAt, SortDirection::Descending };
inline constexpr ListingOrder<UserSort> kUserOrder{ UserSort::Login, SortDirection::Ascending };
inline constexpr ListingOrder<InviteSort> kInviteOrder{ InviteSort::CreatedAt, SortDirection::Descending };
inline constexpr ListingOrder<UploadSort> kUploadOrder{ UploadSort::CreatedAt, SortDirection::Descending };

// monostate：目录的无大小值，或 nullable 时间。二者的排序规则不同，不是数值0。
using ListingKey = std::variant<std::monostate, std::string, std::int64_t>;
template <typename Id>
struct ListingPosition {
    ListingKey key;
    Id id;  // 无论主字段方向如何，ID始终升序。
};
template <typename Field, typename Id>
struct ListingWindow {
    ListingOrder<Field> order;
    PageSize size;
    std::optional<ListingPosition<Id>> after;
};
using NodeWindow = ListingWindow<NodeSort, NodeId>;
using TrashWindow = ListingWindow<TrashSort, TrashId>;
using UserWindow = ListingWindow<UserSort, UserId>;
using InviteWindow = ListingWindow<InviteSort, InviteId>;
using UploadWindow = ListingWindow<UploadSort, UploadId>;

Result<void> validateListingKey(NodeSort, const ListingKey&);
Result<void> validateListingKey(TrashSort, const ListingKey&);
Result<void> validateListingKey(UserSort, const ListingKey&);
Result<void> validateListingKey(InviteSort, const ListingKey&);
Result<void> validateListingKey(UploadSort, const ListingKey&);
inline bool validListingField(NodeSort f) { return f >= NodeSort::Name && f <= NodeSort::UpdatedAt; }
inline bool validListingField(TrashSort f) { return f >= TrashSort::Name && f <= TrashSort::ExpiresAt; }
inline bool validListingField(UserSort f) { return f >= UserSort::Login && f <= UserSort::CreatedAt; }
inline bool validListingField(InviteSort f) { return f >= InviteSort::Status && f <= InviteSort::RevokedAt; }
inline bool validListingField(UploadSort f) { return f >= UploadSort::Name && f <= UploadSort::CompletedAt; }
template <typename Field, typename Id>
Result<void> validateListingWindow(const ListingWindow<Field, Id>& window) {
    if (window.order.direction != SortDirection::Ascending && window.order.direction != SortDirection::Descending)
        return ErrorCode::InvalidArgument;
    if (!validListingField(window.order.field)) return ErrorCode::InvalidArgument;
    return window.after ? validateListingKey(window.order.field, window.after->key) : Result<void>{};
}

enum class InviteStatusRank : std::int64_t { Valid = 0, Exhausted = 1, Expired = 2, Revoked = 3 };
enum class UploadStatusRank : std::int64_t { Active = 0, Completed = 1, NeedsAttention = 2, Cancelled = 3, Expired = 4 };
InviteStatusRank inviteStatusRank(const InviteInfo&, UtcTime asOf) noexcept;
Result<UploadStatusRank> uploadStatusRank(UploadState, bool hasTargetError);
Result<std::int64_t> userRoleRank(UserRole);
inline constexpr std::int64_t userStatusRank(bool enabled) noexcept { return enabled ? 0 : 1; }
inline constexpr std::int64_t kListingCursorVersion = 2;
inline constexpr std::size_t kListingCursorBytes = 2048;
inline constexpr std::size_t kListingCursorPayloadBytes = 1472;
}  // namespace anof
