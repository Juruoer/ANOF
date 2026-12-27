// 定义各类列表的排序字段和续页位置，区分空值、文本和数值排序键。

#pragma once

#include <anof/core/Page.h>
#include <anof/domain/identity/Invite.h>
#include <anof/domain/identity/User.h>
#include <anof/domain/transfer/Upload.h>

#include <variant>

namespace anof {
/// 指定主排序方向，同值项仍按标识升序排列。
enum class SortDirection { Ascending,
                           Descending };

/// 目录与检索结果可以选用的排序字段。
enum class NodeSort { Name,
                      Kind,
                      Size,
                      CreatedAt,
                      UpdatedAt };

/// 回收记录支持的排序字段，包含删除与到期时间。
enum class TrashSort { Name,
                       Kind,
                       Size,
                       DeletedAt,
                       ExpiresAt };

/// 管理员账户列表的排序字段。
enum class UserSort { Login,
                      DisplayName,
                      Role,
                      Status,
                      CreatedAt };

/// 邀请列表的排序字段，状态依赖统一的观察时刻。
enum class InviteSort { Status,
                        UsedCount,
                        MaxUses,
                        CreatedAt,
                        ExpiresAt,
                        RevokedAt };

/// 上传历史的排序字段，完成时间允许缺失。
enum class UploadSort { Name,
                        Size,
                        Status,
                        CreatedAt,
                        CompletedAt };

/// 将列表支持的字段与主排序方向配对。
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

/// monostate：目录的无大小值，或 nullable 时间。二者的排序规则不同，不是数值0。
using ListingKey = std::variant<std::monostate, std::string, std::int64_t>;

/// 保留最后一项的主键值和标识，避免排序并列时遗漏项目。
template <typename Id>
struct ListingPosition {
    ListingKey key;
    Id id;  // 无论主字段方向如何，ID始终升序。
};

/// 定义一次有界查询的顺序、大小与可选续页位置。
template <typename Field, typename Id>
struct ListingWindow {
    ListingOrder<Field> order;
    PageSize size;
    std::optional<ListingPosition<Id>> after;
};

/// 按节点标识续读目录或搜索结果。
using NodeWindow = ListingWindow<NodeSort, NodeId>;

/// 按回收记录标识续页，不能使用子树根标识。
using TrashWindow = ListingWindow<TrashSort, TrashId>;

/// 用账户标识打破用户列表的排序并列。
using UserWindow = ListingWindow<UserSort, UserId>;

/// 指定邀请列表的排序和起点，观察时刻另传。
using InviteWindow = ListingWindow<InviteSort, InviteId>;

/// 在同一账户的上传列表中定位下一页。
using UploadWindow = ListingWindow<UploadSort, UploadId>;

/// 核对续页键的类型与取值范围是否匹配指定排序字段。
Result<void> validateListingKey(NodeSort, const ListingKey&);

/// 核对续页键的类型与取值范围是否匹配指定排序字段。
Result<void> validateListingKey(TrashSort, const ListingKey&);

/// 核对续页键的类型与取值范围是否匹配指定排序字段。
Result<void> validateListingKey(UserSort, const ListingKey&);

/// 核对续页键的类型与取值范围是否匹配指定排序字段。
Result<void> validateListingKey(InviteSort, const ListingKey&);

/// 核对续页键的类型与取值范围是否匹配指定排序字段。
Result<void> validateListingKey(UploadSort, const ListingKey&);
inline bool validListingField(NodeSort f) { return f >= NodeSort::Name && f <= NodeSort::UpdatedAt; }
inline bool validListingField(TrashSort f) { return f >= TrashSort::Name && f <= TrashSort::ExpiresAt; }
inline bool validListingField(UserSort f) { return f >= UserSort::Login && f <= UserSort::CreatedAt; }
inline bool validListingField(InviteSort f) { return f >= InviteSort::Status && f <= InviteSort::RevokedAt; }
inline bool validListingField(UploadSort f) { return f >= UploadSort::Name && f <= UploadSort::CompletedAt; }

/// 检查排序方向和字段，续页时一并检查定位键。
template <typename Field, typename Id>
Result<void> validateListingWindow(const ListingWindow<Field, Id>& window) {
    if (window.order.direction != SortDirection::Ascending && window.order.direction != SortDirection::Descending)
        return ErrorCode::InvalidArgument;
    if (!validListingField(window.order.field)) return ErrorCode::InvalidArgument;
    return window.after ? validateListingKey(window.order.field, window.after->key) : Result<void>{};
}

/// 将上传内部阶段归并为列表排序使用的状态。
enum class UploadStatusRank : std::int64_t { Active = 0,
                                             Completed = 1,
                                             NeedsAttention = 2,
                                             Cancelled = 3,
                                             Expired = 4 };

/// 对上传阶段和目标错误统一分组，供排序与游标编码共用。
Result<UploadStatusRank> uploadStatusRank(UploadState, bool hasTargetError);

/// 将角色转换为稳定的排序值，不依赖枚举的存储顺序。
Result<std::int64_t> userRoleRank(UserRole);

/// 启用账户排在禁用账户之前，降序时由查询反转。
inline constexpr std::int64_t userStatusRank(bool enabled) noexcept { return enabled ? 0 : 1; }
inline constexpr std::int64_t kListingCursorVersion = 2;
inline constexpr std::size_t kListingCursorBytes = 2048;
inline constexpr std::size_t kListingCursorPayloadBytes = 1472;
}  // namespace anof
