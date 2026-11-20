#pragma once
#include <anof/application/RequestContext.h>
#include <anof/application/ports/BrowseMetadataStore.h>
#include <anof/application/transfer/UploadPresentation.h>

namespace anof {
// transport认证游标签名后产生；本结构不是认证能力令牌，应用必须重新检查全部绑定。
enum class ListingScope { Children,
                          Search,
                          Trash,
                          Users,
                          Invites,
                          Uploads };
struct ListingBinding {
    InstanceId instance;
    UserId user;
    ListingScope scope;
    std::optional<SpaceId> space;
    std::optional<NodeId> parent;
    std::optional<NodeId> root;
    std::optional<SearchText> search;
    std::optional<UtcTime> inviteAsOf;
};
// 在授权后的同一快照内，把cursor中的绑定与请求/实例实际值逐字段比较。
Result<void> validateListingBinding(const ListingBinding& supplied, const ListingBinding& expected);
template <typename Field, typename Id>
struct BoundListingCursor {
    ListingBinding binding;
    ListingOrder<Field> order;
    PageSize size;
    ListingPosition<Id> position;
};
template <typename Field, typename Id>
struct BrowsePageCommand {
    ListingOrder<Field> order;
    PageSize size;
    std::optional<BoundListingCursor<Field, Id>> after;
};
// transport不得把签名中的排序/页大小丢弃；应用对照请求再次检查。
template <typename Field, typename Id>
Result<ListingWindow<Field, Id>> checkedListingWindow(const BrowsePageCommand<Field, Id>& command,
                                                      const ListingBinding& expected) {
    ListingWindow<Field, Id> window{ command.order, command.size, {} };
    if (command.after) {
        const auto& cursor = *command.after;
        if (!validateListingBinding(cursor.binding, expected) || cursor.order.field != command.order.field ||
            cursor.order.direction != command.order.direction || cursor.size != command.size) return ErrorCode::InvalidArgument;
        window.after = cursor.position;
    }
    auto valid = validateListingWindow(window);
    if (!valid) return valid.error();
    return window;
}
struct BrowseChildrenCommand : BrowsePageCommand<NodeSort, NodeId> {
    NodeId parent;
};
struct BrowseSearchCommand : BrowsePageCommand<NodeSort, NodeId> {
    SpaceId space;
    SearchText text;
};
struct BrowseTrashCommand : BrowsePageCommand<TrashSort, TrashId> {
    SpaceId space;
    std::optional<NodeId> root;
};
using BrowseUsersCommand = BrowsePageCommand<UserSort, UserId>;
using BrowseInvitesCommand = BrowsePageCommand<InviteSort, InviteId>;
using BrowseUploadsCommand = BrowsePageCommand<UploadSort, UploadId>;
// 保留本次列表使用的过期判断时间，供wire页级as_of与UI状态展示使用。
struct InviteListingPage {
    UtcTime asOf;
    Page<InviteInfo, BoundListingCursor<InviteSort, InviteId>> page;
};
template <class T, class Field, class Id>
using BrowsePage = Page<T, BoundListingCursor<Field, Id>>;
using BrowseNodePage = BrowsePage<NodeDetails, NodeSort, NodeId>;
using BrowseUserPage = BrowsePage<UserProfile, UserSort, UserId>;
struct GetUploadHistoryCommand {
    UploadId id;
};
struct FindUploadHistoryCommand {
    OperationId clientUploadId;
};
struct GetHistoricalTrashCommand {
    TrashId id;
};
struct HideUploadHistoryCommand {
    UploadId id;
};
struct RestoreOriginalPathCommand {
    TrashId id;
    DriveCondition expected;
};
struct HistoricalTrashView {
    InstanceId instance;
    TrashEntry entry;
    SpacePath originalPath;
};
struct UploadHistoryView {
    InstanceId instance;
    Upload upload;
    UploadHistoryVisibility visibility;
    UploadTargetPath targetPath;
};
using BrowseTrashPage = BrowsePage<HistoricalTrashView, TrashSort, TrashId>;
using BrowseUploadPage = BrowsePage<UploadHistoryView, UploadSort, UploadId>;
}  // namespace anof
