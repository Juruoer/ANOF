// 为分页列表、上传可见性和回收站原路径提供一致的读写视图。

#pragma once

#include <anof/application/ports/DriveMetadataStore.h>
#include <anof/domain/browse/Listing.h>
#include <anof/domain/drive/SpacePath.h>

namespace anof {
/// 限定一次目录查询的父节点和分页范围。
struct ChildrenListing {
    Principal actor;
    SpaceId space;
    NodeId parent;
    NodeWindow window;
    QueryBudget budget;
};

/// 绑定检索范围、关键词与结果窗口。
struct SearchListing {
    Principal actor;
    SpaceId space;
    SearchText text;
    NodeWindow window;
    QueryBudget budget;
};

/// 限定回收站查询范围与续页顺序。
struct TrashListing {
    Principal actor;
    SpaceId space;
    std::optional<NodeId> root;
    TrashWindow window;
    QueryBudget budget;
};

/// 按同一观察时刻读取邀请，避免翻页时状态排序漂移。
struct InviteListing {
    Principal actor;
    InviteWindow window;
    UtcTime asOf;  // 由应用从首请求或认证游标取得；整个链固定。
    QueryBudget budget;
};

/// 按类型化排序窗口查询账户。
struct UserListing {
    Principal actor;
    UserWindow window;
    QueryBudget budget;
};

/// 限定上传记录的归属与查询顺序。
struct UploadListing {
    Principal actor;
    UploadWindow window;
    QueryBudget budget;
};

/// 分页读取用于列表展示的记录。展示顺序可由用户选择，恢复扫描必须使用独立的稳定顺序。
/// 在同一授权快照内过滤、排序并定位下一页。可多读一项判断是否还有下一页，返回数量不超过 limit。
/// 扫描受 QueryBudget 约束。耗尽预算时返回 QueryLimitExceeded，不能把部分结果当作完整排序。
class ListingReader {
public:
    virtual ~ListingReader() = default;

    /// 返回目标目录的一页直接子项，不递归展开。
    virtual Result<Page<NodeDetails, ListingPosition<NodeId>>> children(const ChildrenListing&) = 0;

    /// 按给定范围检索节点，遵守查询预算和续页边界。
    virtual Result<Page<NodeDetails, ListingPosition<NodeId>>> search(const SearchListing&) = 0;

    /// 分页读取指定空间的回收记录。
    virtual Result<Page<TrashEntry, ListingPosition<TrashId>>> trash(const TrashListing&) = 0;

    /// 返回一页账户资料，不含验密数据。
    virtual Result<Page<UserProfile, ListingPosition<UserId>>> users(const UserListing&) = 0;

    /// 按固定观察时刻计算邀请状态，续页仍沿用该时刻。
    virtual Result<Page<InviteInfo, ListingPosition<InviteId>>> invites(const InviteListing&) = 0;

    /// 分页读取指定用户可见的上传记录。
    virtual Result<Page<Upload, ListingPosition<UploadId>>> uploads(const UploadListing&) = 0;
};

/// 读取删除时保存的路径，原节点已移动时仍能展示。
class TrashPathReader {
public:
    virtual ~TrashPathReader() = default;

    /// 读取回收条目移入回收站之前的完整路径。
    /// 每个存在的条目必须恰有一个非空路径，末段匹配originalName；缺失为IntegrityError。
    virtual Result<SpacePath> originalPath(TrashId) = 0;

    /// 只返回活动的直接子节点；调用者同事务验证parent路径及授权；文件也返回以识别阻挡。
    virtual Result<std::optional<NodeDetails>> activeChild(SpaceId, NodeId parent, std::string_view name) = 0;
};

/// 随回收记录维护删除时的原始路径。
class TrashPathRepository : public TrashPathReader {
public:
    /// 条目与路径同事务写入；不覆盖已有路径；删trash条目时级联删除，空间根不可入回收站。
    virtual Result<void> insert(TrashId, const SpacePath&) = 0;
};

/// 让分页查询、授权与历史详情共享一致视图。
class BrowseReadSnapshot : public DriveReadSnapshot {
public:
    virtual ListingReader& listings() = 0;
    virtual TrashPathReader& trashPaths() = 0;
};

/// 供回收站路径维护共享写事务。
class BrowseTransaction : public DriveTransaction {
public:
    virtual TrashPathRepository& trashPaths() = 0;
};

/// 为浏览查询和按原路径恢复提供一致的元数据视图。
/// 各视图共用底层连接，同一时刻只能有一个活动事务。恢复的相关写入不能拆到不同存储实例。
class BrowseMetadataStore : public DriveMetadataStore {
public:
    /// 在同一读快照内核对身份和查询范围。
    virtual Result<std::unique_ptr<BrowseReadSnapshot>> beginBrowseRead() = 0;

    /// 为删除上传记录或恢复原路径打开写事务。
    virtual Result<std::unique_ptr<BrowseTransaction>> beginBrowseWrite() = 0;
};
}  // namespace anof
