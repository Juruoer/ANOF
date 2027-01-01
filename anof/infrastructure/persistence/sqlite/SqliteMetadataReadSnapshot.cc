#include <anof/application/ports/BrowseMetadataStore.h>
#include <anof/infrastructure/persistence/sqlite/SqliteAccountDeletionRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteAuthorizationReader.h>
#include <anof/infrastructure/persistence/sqlite/SqliteBlobRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteBrowseRepositories.h>
#include <anof/infrastructure/persistence/sqlite/SqliteInviteRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteListingReader.h>
#include <anof/infrastructure/persistence/sqlite/SqliteMaintenanceStateReader.h>
#include <anof/infrastructure/persistence/sqlite/SqliteMetadataReadSnapshot.h>
#include <anof/infrastructure/persistence/sqlite/SqliteNodeAccountingRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteNodeRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteQuotaRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteSessionRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteSettingsRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteShares.h>
#include <anof/infrastructure/persistence/sqlite/SqliteSpaceRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteStorageRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransferPolicy.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTrashRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTreeRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteUploadRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteUserRepository.h>
#include <anof/infrastructure/persistence/sqlite/internal/ActivityRead.h>
#include <anof/infrastructure/persistence/sqlite/internal/ContentRows.h>
namespace anof::infrastructure::sqlite {
namespace {
// 组合复用查询；对外动态类型只实现 Reader，不能向下转型为 Repository。
/// 只向快照暴露账户查询，口令编码仍按读取预算检查。
class UserView final : public UserReader {
public:
    UserView(SqliteTransactionContext& context, PasswordHashLimits limits) : implementation_(context, limits) {}
    Result<std::optional<UserProfile>> find(UserId id) override { return implementation_.find(id); }
    Result<Page<UserProfile, UserListPosition>> list(PageSize size, std::optional<UserListPosition> after) override {
        return implementation_.list(size, std::move(after));
    }
    Result<std::optional<PasswordSnapshot>> findPassword(LoginName login) override { return implementation_.findPassword(std::move(login)); }
    Result<std::optional<PasswordSnapshot>> findPasswordById(UserId id) override { return implementation_.findPasswordById(id); }
    Result<UserCount> countUsers() override { return implementation_.countUsers(); }

private:
    SqliteUserRepository implementation_;
};

/// 在快照中统计会话，不提供撤销操作。
class SessionView final : public SessionReader, public SessionManagementReader {
public:
    Result<std::vector<ActiveSession>> listActive(UserId user, const SessionCredential& current, UtcTime now) override {
        return implementation_.listActive(user, current, now);
    }
    SessionView(SqliteTransactionContext& context) : implementation_(context) {}
    Result<SessionCount> countActive(UserId id, UtcTime now) override { return implementation_.countActive(id, now); }

private:
    SqliteSessionRepository implementation_;
};

/// 读取邀请资料和历史证据，不改变可见性或使用次数。
class InviteView final : public InviteReader, public InviteHistoryReader {
public:
    Result<InviteKeyId> inviteKeyId() override { return implementation_.inviteKeyId(); }
    Result<std::optional<InviteHistoryRecord>> history(InviteId id) override { return implementation_.history(id); }
    InviteView(SqliteTransactionContext& context) : implementation_(context) {}
    Result<std::optional<InviteInfo>> find(InviteId id) override { return implementation_.find(id); }

private:
    SqliteInviteRepository implementation_;
};

/// 在同一视图中读取空间及访问范围。
class SpaceView final : public SpaceReader {
public:
    SpaceView(SqliteTransactionContext& context) : implementation_(context) {}
    Result<std::optional<Space>> find(SpaceId id) override { return implementation_.find(id); }
    Result<std::optional<Space>> findPrivate(UserId id) override { return implementation_.findPrivate(id); }
    Result<std::vector<Space>> listAccessible(UserId id) override { return implementation_.listAccessible(id); }

private:
    SqliteSpaceRepository implementation_;
};

/// 提供活动路径和名称查询，无权登记新节点。
class NodeView final : public NodeReader {
public:
    NodeView(SqliteTransactionContext& context) : implementation_(context) {}
    Result<DirectoryPath> findActiveDirectoryPath(SpaceId space, NodeId parent) override {
        return implementation_.findActiveDirectoryPath(space, parent);
    }
    Result<bool> activeNameExists(SpaceId space, NodeId parent, const std::string& name) override {
        return implementation_.activeNameExists(space, parent, name);
    }
    Result<std::optional<NodeDetails>> find(NodeId id) override { return implementation_.find(id); }
    Result<Page<NodeDetails, ChildPosition>> listChildren(SpaceId space, NodeId parent, PageSize size,
                                                          std::optional<ChildPosition> after) override {
        return implementation_.listChildren(space, parent, size, std::move(after));
    }

private:
    SqliteNodeRepository implementation_;
};

/// 读取当前快照中指定归属的额度与预留。
class QuotaView final : public QuotaReader {
public:
    QuotaView(SqliteTransactionContext& context) : implementation_(context) {}
    Result<QuotaSnapshot> get(const QuotaScope& scope) override { return implementation_.get(scope); }

private:
    SqliteQuotaRepository implementation_;
};

/// 按快照读取实例设置，后续修改不改变本次视图。
class SettingsView final : public SettingsReader {
public:
    SettingsView(SqliteTransactionContext& context) : implementation_(context) {}
    Result<std::optional<InstanceSettings>> get() override { return implementation_.get(); }

private:
    SqliteSettingsRepository implementation_;
};

/// 复用上传查询和巡检逻辑，不暴露状态替换入口。
class UploadView final : public UploadReader, public UploadCapacityReader, public UploadDeletionReader {
    SqliteUploadRepository impl_;

public:
    Result<std::optional<UploadDeletion>> deletionById(UserId user, UploadId id) override { return impl_.deletionById(user, id); }
    Result<std::optional<UploadDeletion>> deletionByKey(UserId user, OperationId key) override { return impl_.deletionByKey(user, key); }
    explicit UploadView(SqliteTransactionContext& c) : impl_(c) {}
    Result<std::optional<Upload>> find(UploadId id) override { return impl_.find(id); }
    Result<std::optional<Upload>> findByClientId(UserId u, OperationId id) override { return impl_.findByClientId(u, id); }
    Result<UserUploadCounts> userCounts(UserId u) override { return impl_.userCounts(u); }
    Result<UploadCounts> counts(UserId u) override { return impl_.counts(u); }
    Result<Page<Upload, UploadPosition>> list(UserId u, PageSize s, std::optional<UploadPosition> p) override { return impl_.list(u, s, p); }
    Result<Page<Upload, UploadPosition>> scan(UploadScan scan, UtcTime n, PageSize s,
                                              std::optional<UploadPosition> p) override {
        return impl_.scan(scan, n, s, p);
    }
    Result<ByteCount> unwrittenCommitment() override { return impl_.unwrittenCommitment(); }
};
/// 查询对象及引用，不能通过读取视图更改回收阶段。
class BlobView final : public BlobReader {
    SqliteBlobRepository impl_;

public:
    explicit BlobView(SqliteTransactionContext& c) : impl_(c) {}
    Result<std::optional<Blob>> find(BlobId id) override { return impl_.find(id); }
    Result<std::optional<Blob>> findByNode(NodeId id) override { return impl_.findByNode(id); }
    Result<std::optional<BlobId>> candidateForUpload(UploadId id) override { return impl_.candidateForUpload(id); }
    Result<bool> hasNodeReference(BlobId id) override { return impl_.hasNodeReference(id); }
    Result<bool> hasUploadReference(BlobId id) override { return impl_.hasUploadReference(id); }
    Result<Page<Blob, BlobId>> list(PageSize s, std::optional<BlobId> p) override { return impl_.list(s, p); }
};
/// 读取物理使用量与尚未释放的预留。
class StorageView final : public StorageReader {
    SqliteStorageRepository impl_;

public:
    explicit StorageView(SqliteTransactionContext& c) : impl_(c) {}
    Result<StorageSnapshot> get() override { return impl_.get(); }
};
/// 只读取活动和已删除子树，保留原查询预算。
class TreeView final : public TreeReader {
    SqliteTreeRepository impl_;

public:
    explicit TreeView(SqliteTransactionContext& c) : impl_(c) {}
    Result<TreeSnapshot> activeSubtree(NodeId id, QueryBudget b) override { return impl_.activeSubtree(id, b); }
    Result<TreeSnapshot> trashSubtree(TrashId id, QueryBudget b) override { return impl_.trashSubtree(id, b); }
};
/// 在同一视图中查询回收站条目及过期位置。
class TrashView final : public TrashReader {
    SqliteTrashRepository impl_;

public:
    explicit TrashView(SqliteTransactionContext& c) : impl_(c) {}
    Result<std::optional<TrashEntry>> find(TrashId id) override { return impl_.find(id); }
    Result<Page<TrashEntry, TrashExpiryPosition>> expired(UtcTime n, PageSize s,
                                                          std::optional<TrashExpiryPosition> p) override {
        return impl_.expired(n, s, p);
    }
};
/// 读取全局节点用量，与快照内的节点状态对应。
class NodeAccountingView final : public NodeAccountingReader {
    SqliteNodeAccountingRepository impl_;

public:
    explicit NodeAccountingView(SqliteTransactionContext& c) : impl_(c) {}
    Result<NodeAccounting> get() override { return impl_.get(); }
};
/// 提供对象回收候选和删除阶段查询，不允许抢占候选。
class BlobLifecycleView final : public BlobLifecycleReader {
    SqliteBlobRepository impl_;

public:
    explicit BlobLifecycleView(SqliteTransactionContext& c) : impl_(c) {}
    Result<std::optional<BlobRecord>> record(BlobId id) override { return impl_.record(id); }
    Result<Page<BlobRecord, BlobGcPosition>> gcCandidates(UtcTime n, PageSize s, std::optional<BlobGcPosition> p) override {
        return impl_.gcCandidates(n, s, p);
    }
    Result<Page<BlobRecord, BlobId>> deleting(PageSize s, std::optional<BlobId> p) override { return impl_.deleting(s, p); }
    Result<GcStatistics> gcStatistics() override { return impl_.gcStatistics(); }
};
/// 区分删除时保存的路径与现有活动子项。
class PathView final : public TrashPathReader {
public:
    explicit PathView(SqliteTransactionContext& c) : impl_(c) {}
    Result<SpacePath> originalPath(TrashId id) override { return impl_.originalPath(id); }
    Result<std::optional<NodeDetails>> activeChild(SpaceId s, NodeId p, std::string_view n) override { return impl_.activeChild(s, p, n); }

private:
    SqliteTrashPathRepository impl_;
};
/// 只读访问注销任务和未结上传责任。
class DeletionView final : public AccountDeletionReader {
    SqliteAccountDeletionRepository impl_;

public:
    Result<DeletionListPage> listDeletions(const DeletionListing& query) { return impl_.listDeletions(query); }
    explicit DeletionView(SqliteTransactionContext& c) : impl_(c) {}
    Result<std::optional<AccountLifecycle>> lifecycle(UserId u) override { return impl_.lifecycle(u); }
    Result<std::optional<AccountDeletionTask>> findTask(UserId u) override { return impl_.findTask(u); }
    Result<Page<AccountDeletionTask, UserId>> unfinished(PageSize s, std::optional<UserId> p) override { return impl_.unfinished(s, p); }
    Result<Page<Upload, UploadId>> transferResponsibilities(UserId u, PageSize s, std::optional<UploadId> p) override {
        return impl_.transferResponsibilities(u, s, p);
    }
};
/// 在一条只读事务中向各业务端口提供一致的元数据视图。
/// 开始快照后，各读取器借用同一个上下文。销毁快照时先释放读取器，再结束事务并归还连接。
class Snapshot final : public ShareQueries<ShareReader>, public DeletionListingSnapshot, public TransferPolicyReader, public DownloadConcurrencyReader, public ContentReader, public ActivityReader {
public:
    Result<Page<SecurityEvent, ActivityPosition>> securityEvents(const ActivityQuery& q) override { return detail::securityEvents(context_, q); }
    Result<Page<AdminAuditEvent, ActivityPosition>> auditEvents(const ActivityQuery& q) override { return detail::auditEvents(context_, q); }
    Result<StorageComposition> storageComposition(UtcTime at, QueryBudget b) override { return detail::storageComposition(context_, at, b); }
    Result<ContentBinding> contentBinding() override { return detail::ContentRows(context_).contentBinding(); }
    /// 读取上传当前拥有的内容确认点。
    Result<ContentCheckpoint> checkpoint(UploadId id) override { return detail::ContentRows(context_).checkpoint(id); }
    /// 读取已发布对象拥有的内容确认点。
    Result<ContentCheckpoint> checkpoint(BlobId id) override { return detail::ContentRows(context_).checkpoint(id); }
    Result<VersionWindow> versions(ContentId id, VersionRange range) override { return detail::ContentRows(context_).versions(id, range); }
    Result<ByteCount> unwrittenPhysicalBytes() override { return detail::ContentRows(context_).unwrittenPhysicalBytes(); }

    Snapshot(SqliteConnection& connection, bool& active, PasswordHashLimits limits)
        : ShareQueries(context_, limits), context_(connection, active), authorization_(context_), users_(context_, limits), sessions_(context_), invites_(context_), spaces_(context_), nodes_(context_), quotas_(context_), settings_(context_), uploads_(context_), blobs_(context_), storage_(context_), tree_(context_), trash_(context_), lifecycle_(context_), nodeAccounting_(context_), maintenance_(context_), listings_(context_, limits), paths_(context_), deletions_(context_) {}
    Result<ConcurrencyLimitSetting> downloadLimit(UserId id) override { return policies_.downloadLimit(id); }
    Result<UploadLimitSetting> uploadLimit(UserId id) override { return policies_.uploadLimit(id); }
    Result<RateSetting> instanceRates() override { return policies_.instanceRates(); }
    Result<RateSetting> userRates(UserId id) override { return policies_.userRates(id); }
    Result<DeletionListPage> listDeletions(const DeletionListing& query) override { return deletions_.listDeletions(query); }
    AccountDeletionReader& deletions() override { return deletions_; }
    /// 仅启动一次只读事务，不能与同一连接上的写事务并存。
    Result<void> begin() { return context_.beginRead(); }
    AuthorizationReader& authorization() override { return authorization_; }
    UserReader& users() override { return users_; }
    SessionReader& sessions() override { return sessions_; }
    InviteReader& invites() override { return invites_; }
    SpaceReader& spaces() override { return spaces_; }
    NodeReader& nodes() override { return nodes_; }
    QuotaReader& quotas() override { return quotas_; }
    SettingsReader& settings() override { return settings_; }
    UploadReader& uploads() override { return uploads_; }
    BlobReader& blobs() override { return blobs_; }
    StorageReader& storage() override { return storage_; }

    TreeReader& tree() override { return tree_; }
    TrashReader& trash() override { return trash_; }
    BlobLifecycleReader& blobLifecycle() override { return lifecycle_; }
    NodeAccountingReader& nodeAccounting() override { return nodeAccounting_; }
    ListingReader& listings() override { return listings_; }
    TrashPathReader& trashPaths() override { return paths_; }
    MaintenanceStateReader& maintenanceState() override { return maintenance_; }

private:
    SqliteTransactionContext context_;
    SqliteAuthorizationReader authorization_;
    UserView users_;
    SessionView sessions_;
    InviteView invites_;
    SpaceView spaces_;
    NodeView nodes_;
    QuotaView quotas_;
    SettingsView settings_;
    UploadView uploads_;
    BlobView blobs_;
    StorageView storage_;
    TreeView tree_;
    TrashView trash_;
    BlobLifecycleView lifecycle_;
    NodeAccountingView nodeAccounting_;
    SqliteMaintenanceStateReader maintenance_;
    SqliteListingReader listings_;
    PathView paths_;
    DeletionView deletions_;
    SqliteTransferPolicy policies_{ context_ };
};
}  // namespace

Result<std::unique_ptr<DeletionListingSnapshot>> makeSqliteDeletionListingSnapshot(SqliteConnection& connection,
                                                                                   bool& active,
                                                                                   PasswordHashLimits limits) {
    auto snapshot = std::make_unique<Snapshot>(connection, active, limits);
    auto begun = snapshot->begin();
    if (!begun) return begun.error();
    return std::unique_ptr<DeletionListingSnapshot>(std::move(snapshot));
}
Result<std::unique_ptr<BrowseReadSnapshot>> makeSqliteBrowseReadSnapshot(SqliteConnection& c, bool& active, PasswordHashLimits limits) {
    auto s = makeSqliteDeletionListingSnapshot(c, active, limits);
    if (!s) return s.error();
    return std::unique_ptr<BrowseReadSnapshot>(std::move(s).value());
}
Result<std::unique_ptr<DriveReadSnapshot>> makeSqliteDriveReadSnapshot(SqliteConnection& c, bool& active, PasswordHashLimits limits) {
    auto s = makeSqliteBrowseReadSnapshot(c, active, limits);
    if (!s) return s.error();
    return std::unique_ptr<DriveReadSnapshot>(std::move(s).value());
}
Result<std::unique_ptr<TransferReadSnapshot>> makeSqliteTransferReadSnapshot(SqliteConnection& c, bool& active, PasswordHashLimits limits) {
    auto s = makeSqliteBrowseReadSnapshot(c, active, limits);
    if (!s) return s.error();
    return std::unique_ptr<TransferReadSnapshot>(std::move(s).value());
}
Result<std::unique_ptr<MetadataReadSnapshot>> makeSqliteReadSnapshot(SqliteConnection& c, bool& active, PasswordHashLimits limits) {
    auto snapshot = makeSqliteTransferReadSnapshot(c, active, limits);
    if (!snapshot) return snapshot.error();
    return std::unique_ptr<MetadataReadSnapshot>(std::move(snapshot).value());
}
}  // namespace anof::infrastructure::sqlite
