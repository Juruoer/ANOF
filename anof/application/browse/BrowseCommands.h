// 定义列表查询、历史隐藏与恢复请求所需的筛选和游标信息。

#pragma once
#include <anof/application/RequestContext.h>
#include <anof/application/ports/BrowseMetadataStore.h>
#include <anof/application/transfer/UploadPresentation.h>

namespace anof {
/// transport认证游标签名后产生；本结构不是认证能力令牌，应用必须重新检查全部绑定。
enum class ListingScope { Children,
                          Search,
                          Trash,
                          Users,
                          Invites,
                          Uploads };

/// 记录游标所属实例、操作者和查询范围，防止跨查询复用。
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

/// 在授权后的同一快照内，把cursor中的绑定与请求/实例实际值逐字段比较。
Result<void> validateListingBinding(const ListingBinding& supplied, const ListingBinding& expected);

/// 把续页位置与原查询的排序、页大小和可见范围绑定。
template <typename Field, typename Id>
struct BoundListingCursor {
    ListingBinding binding;
    ListingOrder<Field> order;
    PageSize size;
    ListingPosition<Id> position;
};

/// 首屏省略 after，续页需沿用原排序和页大小。
template <typename Field, typename Id>
struct BrowsePageCommand {
    ListingOrder<Field> order;
    PageSize size;
    std::optional<BoundListingCursor<Field, Id>> after;
};

/// transport不得把签名中的排序/页大小丢弃；应用对照请求再次检查。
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

/// 分页读取指定父目录的直接子项。
struct BrowseChildrenCommand : BrowsePageCommand<NodeSort, NodeId> {
    NodeId parent;
};

/// 在指定空间内按检索文本查找节点。
struct BrowseSearchCommand : BrowsePageCommand<NodeSort, NodeId> {
    SpaceId space;
    SearchText text;
};

/// 按空间列出回收记录，可进一步限定根节点。
struct BrowseTrashCommand : BrowsePageCommand<TrashSort, TrashId> {
    SpaceId space;
    std::optional<NodeId> root;
};

/// 按用户字段排序查询账户列表。
using BrowseUsersCommand = BrowsePageCommand<UserSort, UserId>;

/// 分页读取可见邀请，续页沿用首次查询的状态判断时间。
using BrowseInvitesCommand = BrowsePageCommand<InviteSort, InviteId>;

/// 按上传字段分页查询当前账户的记录。
using BrowseUploadsCommand = BrowsePageCommand<UploadSort, UploadId>;

/// 保留本次列表使用的过期判断时间，供wire页级as_of与UI状态展示使用。
struct InviteListingPage {
    UtcTime asOf;
    Page<InviteInfo, BoundListingCursor<InviteSort, InviteId>> page;
};

/// 将数据项和绑定查询条件的下一页游标一起返回。
template <class T, class Field, class Id>
using BrowsePage = Page<T, BoundListingCursor<Field, Id>>;

/// 目录浏览与搜索共用的节点结果页。
using BrowseNodePage = BrowsePage<NodeDetails, NodeSort, NodeId>;

/// 按用户标识消除排序并列的账户结果页。
using BrowseUserPage = BrowsePage<UserProfile, UserSort, UserId>;

/// 按服务端上传标识读取历史详情。
struct GetUploadHistoryCommand {
    UploadId id;
};

/// 按当前账户的客户端操作号查找原上传任务。
struct FindUploadHistoryCommand {
    OperationId clientUploadId;
};

/// 读取回收记录及删除时保存的路径。
struct GetHistoricalTrashCommand {
    TrashId id;
};

/// 隐藏上传历史，保留用于查重和清理的任务记录。
struct HideUploadHistoryCommand {
    UploadId id;
};

/// 按回收记录版本尝试恢复到原路径。
struct RestoreOriginalPathCommand {
    TrashId id;
    DriveCondition expected;
};

/// 保留删除时的路径，即使原目录已变动也可展示。
struct HistoricalTrashView {
    InstanceId instance;
    TrashEntry entry;
    SpacePath originalPath;
};

/// 组合任务快照、可见性和目标路径的解析结果。
struct UploadHistoryView {
    InstanceId instance;
    Upload upload;
    UploadHistoryVisibility visibility;
    UploadTargetPath targetPath;
};

/// 携带原路径的回收记录页。
using BrowseTrashPage = BrowsePage<HistoricalTrashView, TrashSort, TrashId>;

/// 携带路径解析结果的上传记录页。
using BrowseUploadPage = BrowsePage<UploadHistoryView, UploadSort, UploadId>;
}  // namespace anof
