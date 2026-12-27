// 为文件、账户、邀请和上传列表提供快照内的分页查询。

#pragma once
#include <anof/application/ports/BrowseMetadataStore.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransactionContext.h>
namespace anof::infrastructure::sqlite {
/// 在当前快照内按身份、筛选条件和查询预算分页读取列表。
/// 续页位置指向上一页末项，不保留数据库游标。下一次查询仍须核对访问范围。
class SqliteListingReader final : public ListingReader {
public:
    SqliteListingReader(SqliteTransactionContext& c, PasswordHashLimits limits) : context_(c), limits_(limits) {}
    /// 先核对活动父路径，再列出直接子项。
    Result<Page<NodeDetails, ListingPosition<NodeId>>> children(const ChildrenListing&) override;
    /// 在可访问空间中按字面子串查找活动节点。
    Result<Page<NodeDetails, ListingPosition<NodeId>>> search(const SearchListing&) override;
    /// 按回收站条目分页，不展开每一棵已删除的子树。
    Result<Page<TrashEntry, ListingPosition<TrashId>>> trash(const TrashListing&) override;
    /// 按账户列表条件读取资料，不带口令编码。
    Result<Page<UserProfile, ListingPosition<UserId>>> users(const UserListing&) override;
    /// 按邀请列表条件返回公开资料，不解封令牌。
    Result<Page<InviteInfo, ListingPosition<InviteId>>> invites(const InviteListing&) override;
    /// 在指定账户的可见历史中按上传排序键续页。
    Result<Page<Upload, ListingPosition<UploadId>>> uploads(const UploadListing&) override;

private:
    SqliteTransactionContext& context_;
    PasswordHashLimits limits_;
};
}  // namespace anof::infrastructure::sqlite
