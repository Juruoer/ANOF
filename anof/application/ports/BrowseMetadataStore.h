#pragma once

#include <anof/application/ports/DriveMetadataStore.h>
#include <anof/domain/browse/Listing.h>
#include <anof/domain/drive/SpacePath.h>

namespace anof {
struct ChildrenListing {
    Principal actor;
    SpaceId space;
    NodeId parent;
    NodeWindow window;
    QueryBudget budget;
};
struct SearchListing {
    Principal actor;
    SpaceId space;
    SearchText text;
    NodeWindow window;
    QueryBudget budget;
};
struct TrashListing {
    Principal actor;
    SpaceId space;
    std::optional<NodeId> root;
    TrashWindow window;
    QueryBudget budget;
};
struct InviteListing {
    Principal actor;
    InviteWindow window;
    UtcTime asOf;  // 由应用从首请求或认证游标取得；整个链固定。
    QueryBudget budget;
};
struct UserListing {
    Principal actor;
    UserWindow window;
    QueryBudget budget;
};
struct UploadListing {
    Principal actor;
    UploadWindow window;
    QueryBudget budget;
};
// 只读展示查询，与恢复scan/按ID查询分离。不得把分页排序复用到恢复扫描中。
// 每次调用在同一授权快照中完成过滤、排序和seek；最多返回limit项。
// 可以读取limit+1条有序结果判断next；底层扫描仍受QueryBudget约束。
// 数据库预算耗尽返回QueryLimitExceeded，不能返回部分集合冒充完整排序。
class ListingReader {
public:
    virtual ~ListingReader() = default;
    virtual Result<Page<NodeDetails, ListingPosition<NodeId>>> children(const ChildrenListing&) = 0;
    virtual Result<Page<NodeDetails, ListingPosition<NodeId>>> search(const SearchListing&) = 0;
    virtual Result<Page<TrashEntry, ListingPosition<TrashId>>> trash(const TrashListing&) = 0;
    virtual Result<Page<UserProfile, ListingPosition<UserId>>> users(const UserListing&) = 0;
    virtual Result<Page<InviteInfo, ListingPosition<InviteId>>> invites(const InviteListing&) = 0;
    virtual Result<Page<Upload, ListingPosition<UploadId>>> uploads(const UploadListing&) = 0;
};
struct UploadHistoryVisibility {
    UploadId id;
    std::optional<UtcTime> hiddenAt;
};
class UploadHistoryReader {
public:
    virtual ~UploadHistoryReader() = default;
    // 只查询本用户拥有且仍保留的上传；其他用户/已清理统一NotFound。
    virtual Result<UploadHistoryVisibility> visibility(UserId, UploadId) = 0;
};
class UploadHistoryRepository : public UploadHistoryReader {
public:
    // 复核所有权、终态；重复隐藏保留首次时间。未知提交由外层commit传播。
    // 不更新Upload generation/terminalAt/cleanupPending，不改变counts或按键查询。
    virtual Result<UploadHistoryVisibility> hide(UserId, UploadId, UtcTime) = 0;
};
class TrashPathReader {
public:
    virtual ~TrashPathReader() = default;
    // 每个存在的条目必须恰有一个非空路径，末段匹配originalName；缺失为IntegrityError。
    virtual Result<SpacePath> originalPath(TrashId) = 0;
    // 只返回活动的直接子节点；调用者同事务验证parent路径及授权；文件也返回以识别阻挡。
    virtual Result<std::optional<NodeDetails>> activeChild(SpaceId, NodeId parent, std::string_view name) = 0;
};
class TrashPathRepository : public TrashPathReader {
public:
    // 条目与路径同事务写入；不覆盖已有路径；删trash条目时级联删除，空间根不可入回收站。
    virtual Result<void> insert(TrashId, const SpacePath&) = 0;
};
struct UploadHistoryHiddenEvent {
    RequestId requestId;
    UserId actor;
    UploadId upload;
    UtcTime occurredAt;
};
class BrowseAuditRepository {
public:
    virtual ~BrowseAuditRepository() = default;
    // 仅首次隐藏追加；与隐藏同事务。无路径、凭据或秘密内容。
    virtual Result<void> append(const UploadHistoryHiddenEvent&) = 0;
};
class BrowseReadSnapshot : public DriveReadSnapshot {
public:
    virtual ListingReader& listings() = 0;
    virtual UploadHistoryReader& uploadHistory() = 0;
    virtual TrashPathReader& trashPaths() = 0;
};
class BrowseTransaction : public DriveTransaction {
public:
    virtual UploadHistoryRepository& uploadHistory() = 0;
    virtual TrashPathRepository& trashPaths() = 0;
    virtual BrowseAuditRepository& browseAudit() = 0;
};
// 所有视图共享底层连接与单活动事务限制，禁止以独立store拼接恢复/隐藏事务。
// 此端口在适配器实现后接入；不是默认成功或兼容回退。
class BrowseMetadataStore : public DriveMetadataStore {
public:
    virtual Result<std::unique_ptr<BrowseReadSnapshot>> beginBrowseRead() = 0;
    virtual Result<std::unique_ptr<BrowseTransaction>> beginBrowseWrite() = 0;
};
}  // namespace anof
