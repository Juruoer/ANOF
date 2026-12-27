// 验证分页绑定、历史可见性、原路径恢复与备份后的数据状态。

#define BOOST_TEST_MODULE BrowseServiceIntegration
#include <anof/application/browse/BrowseService.h>
#include <anof/runtime/InstanceMaintenance.h>
#include <tests/integration/BrowseFaultStore.h>
#include <tests/integration/DriveFixture.h>
using namespace anof;
using namespace anof::testing::drive;
namespace {
BrowseService service(Fixture& f) {
    auto* store = dynamic_cast<BrowseMetadataStore*>(&f.store());
    BOOST_REQUIRE(store);
    return { *store, *f.resources.clock, *f.resources.nodeIds };
}
BrowseMetadataStore& store(Fixture& f) { return dynamic_cast<BrowseMetadataStore&>(f.store()); }
NodeCondition tag(const NodeDetails& n) { return { n.metadata.id, n.metadata.revision }; }
RestoreOriginalPathCommand restore(const TrashView& t) { return { t.entry.id, TrashCondition{ t.entry.id, t.entry.revision } }; }
BrowseChildrenCommand children(Space, NodeId id, std::int64_t size = 100) { return { { kNodeOrder, PageSize::from(size).value(), {} }, id }; }
template <class T>
void error(Result<T> r, ErrorCode code) {
    BOOST_REQUIRE(!r);
    BOOST_CHECK(r.error().code == code);
}
std::int64_t used(Fixture& f, const QuotaScope& scope) {
    auto r = take(store(f).beginBrowseRead());
    return take(r->quotas().get(scope)).state.used.nodes.value();
}
}  // namespace

// 排序续页时复核原查询范围和当前访问权限。
BOOST_AUTO_TEST_CASE(sorted_pages_recheck_binding_and_authority) {
    Fixture f;
    for (auto name : { "c", "a", "b" }) f.mkdir(*f.admin, *f.personal, f.personal->rootNodeId, name);
    auto s = service(f);
    auto c = children(*f.personal, f.personal->rootNodeId, 2);
    auto first = take(s.execute(*f.admin, c));
    BOOST_REQUIRE_EQUAL(first.items.size(), 2);
    BOOST_CHECK_EQUAL(first.items[0].metadata.name, "a");
    BOOST_REQUIRE(first.next);
    c.after = first.next;
    auto last = take(s.execute(*f.admin, c));
    BOOST_REQUIRE_EQUAL(last.items.size(), 1);
    BOOST_CHECK_EQUAL(last.items[0].metadata.name, "c");
    BOOST_CHECK(!last.next);
    c.size = PageSize::from(1).value();
    error(s.execute(*f.admin, c), ErrorCode::InvalidArgument);
    c.size = PageSize::from(2).value();
    c.order.direction = SortDirection::Descending;
    error(s.execute(*f.admin, c), ErrorCode::InvalidArgument);
    c.order = kNodeOrder;
    c.after->binding.instance = InstanceId::parse("00000000-0000-4000-8000-000000000001").value();
    error(s.execute(*f.admin, c), ErrorCode::InvalidArgument);
    auto member = f.member("alice");
    error(s.execute(member, children(*f.personal, f.personal->rootNodeId)), ErrorCode::NotFound);
    error(s.execute(member, BrowseUsersCommand{ kUserOrder, {}, {} }), ErrorCode::Forbidden);
    error(s.execute(member, BrowseInvitesCommand{ kInviteOrder, {}, {} }), ErrorCode::Forbidden);
    auto users = take(s.execute(*f.admin, BrowseUsersCommand{ kUserOrder, PageSize::from(100).value(), {} }));
    BOOST_CHECK_EQUAL(users.items.size(), 2);
    auto search = take(s.execute(*f.admin, BrowseSearchCommand{ { kNodeOrder, {}, {} }, f.personal->id, SearchText::parse("b").value() }));
    BOOST_REQUIRE_EQUAL(search.items.size(), 1);
    BOOST_CHECK_EQUAL(search.items[0].metadata.name, "b");
}

// 邀请状态在整条分页链中按第一页的时间判断。
BOOST_AUTO_TEST_CASE(invite_chain_retains_first_expiry_reference) {
    Fixture f;
    for (int i = 0; i < 3; ++i) take(anof::testing::issueTestInvite(f.root, *f.admin));
    auto s = service(f);
    BrowseInvitesCommand c{ kInviteOrder, PageSize::from(1).value(), {} };
    auto first = take(s.execute(*f.admin, c));
    BOOST_REQUIRE(first.page.next);
    c.after = first.page.next;
    auto second = take(s.execute(*f.admin, c));
    BOOST_CHECK(first.asOf == second.asOf);
    BOOST_CHECK(first.page.items[0].id != second.page.items[0].id);
    c.after->binding.inviteAsOf.reset();
    error(s.execute(*f.admin, c), ErrorCode::InvalidArgument);
}

// 隐藏历史不改变上传标识、占用计数和登记重放结果。
BOOST_AUTO_TEST_CASE(hiding_preserves_upload_identity_counts_and_replay) {
    Fixture f;
    auto u = f.publish(f.createUpload(f.personal->rootNodeId, "file"));
    auto member = f.member("alice");
    auto s = service(f);
    error(s.execute(member, HideUploadHistoryCommand{ u.id }), ErrorCode::NotFound);
    auto open = f.createUpload(f.personal->rootNodeId, "pending");
    error(s.execute(*f.admin, HideUploadHistoryCommand{ open.id }), ErrorCode::UploadStateConflict);
    auto hidden = take(s.execute(*f.admin, HideUploadHistoryCommand{ u.id }));
    BOOST_REQUIRE(hidden.hiddenAt);
    BOOST_CHECK(hidden.hiddenAt == take(s.execute(*f.admin, HideUploadHistoryCommand{ u.id })).hiddenAt);
    auto list = take(s.execute(*f.admin, BrowseUploadsCommand{ kUploadOrder, {}, {} }));
    BOOST_REQUIRE_EQUAL(list.items.size(), 1);
    BOOST_CHECK(list.items[0].upload.id == open.id);
    auto view = take(s.execute(*f.admin, FindUploadHistoryCommand{ u.clientUploadId }));
    BOOST_CHECK(view.visibility.hiddenAt == hidden.hiddenAt);
    auto presented = take(f.uploads().view(*f.admin, u.id));
    BOOST_CHECK(presented.presentation.historyHiddenAt == hidden.hiddenAt);
    BOOST_CHECK(presented.presentation.originalTarget == u.original.target);
    error(f.uploads().view(member, u.id), ErrorCode::NotFound);
    BOOST_CHECK(view.upload.generation == u.generation);
    BOOST_CHECK(view.upload.terminalAt == u.terminalAt);
    BOOST_CHECK(view.upload.cleanupPending == u.cleanupPending);
    {
        auto r = take(store(f).beginBrowseRead());
        BOOST_CHECK_EQUAL(take(r->uploads().counts(u.userId)).retainedUser, 2);
    }
    f.reopen();
    BOOST_CHECK(take(service(f).execute(*f.admin, GetUploadHistoryCommand{ u.id })).visibility.hiddenAt == hidden.hiddenAt);
}

// 目标目录消失后不能仅凭同名目录重定向上传。
BOOST_AUTO_TEST_CASE(target_path_tracks_ids_and_never_redirects_to_same_named_directory) {
    Fixture f;
    auto dir = f.mkdir(*f.admin, *f.personal, f.personal->rootNodeId, "parent");
    auto u = f.createUpload(dir.metadata.id, "file");
    auto s = service(f);
    auto view = take(s.execute(*f.admin, GetUploadHistoryCommand{ u.id }));
    BOOST_CHECK_EQUAL(std::get<SpacePath>(view.targetPath).display(), "/parent/file");
    dir = take(f.service().execute(*f.admin, UpdateNodeCommand{ dir.metadata.id, tag(f.node(dir.metadata.id)), {}, "renamed" }));
    view = take(s.execute(*f.admin, GetUploadHistoryCommand{ u.id }));
    BOOST_CHECK_EQUAL(std::get<SpacePath>(view.targetPath).display(), "/renamed/file");
    take(f.service().execute(*f.admin, TrashNodeCommand{ dir.metadata.id, tag(dir) }));
    f.mkdir(*f.admin, *f.personal, f.personal->rootNodeId, "renamed");
    view = take(s.execute(*f.admin, GetUploadHistoryCommand{ u.id }));
    BOOST_CHECK(std::holds_alternative<TargetPathUnavailable>(view.targetPath));
    auto presented = take(f.uploads().view(*f.admin, u.id));
    BOOST_CHECK(std::holds_alternative<TargetPathUnavailable>(presented.presentation.targetPath));
    BOOST_CHECK(presented.presentation.originalTarget == u.original.target);
    f.createUpload(f.personal->rootNodeId, "available");
    auto page = take(s.execute(*f.admin, BrowseUploadsCommand{ kUploadOrder, PageSize::from(100).value(), {} }));
    BOOST_REQUIRE_EQUAL(page.items.size(), 2);
    BOOST_CHECK_EQUAL(std::count_if(page.items.begin(), page.items.end(), [](const auto& item) {
                          return std::holds_alternative<TargetPathUnavailable>(item.targetPath);
                      }),
                      1);
}

// 保留删除时的原路径，并在一次事务中重建缺失的祖先。
BOOST_AUTO_TEST_CASE(original_path_is_immutable_and_missing_ancestors_are_created_atomically) {
    Fixture f;
    auto a = f.mkdir(*f.admin, *f.personal, f.personal->rootNodeId, "a");
    auto b = f.mkdir(*f.admin, *f.personal, a.metadata.id, "b");
    auto child = f.mkdir(*f.admin, *f.personal, b.metadata.id, "child");
    auto t = take(f.service().execute(*f.admin, TrashNodeCommand{ child.metadata.id, tag(child) }));
    auto s = service(f);
    auto evidence = take(s.execute(*f.admin, GetHistoricalTrashCommand{ t.entry.id }));
    BOOST_CHECK_EQUAL(evidence.originalPath.display(), "/a/b/child");
    BOOST_CHECK_EQUAL(t.originalPath.display(), "/a/b/child");
    RestoreOriginalPathCommand wrongKind{ t.entry.id, tag(child) };
    error(s.execute(*f.admin, wrongKind), ErrorCode::PreconditionFailed);
    auto outsider = f.member("outsider");
    error(s.execute(outsider, wrongKind), ErrorCode::NotFound);
    a = take(f.service().execute(*f.admin, UpdateNodeCommand{ a.metadata.id, tag(f.node(a.metadata.id)), {}, "elsewhere" }));
    auto before = used(f, SpaceQuota{ f.personal->id });
    auto result = take(s.execute(*f.admin, restore(t)));
    BOOST_CHECK(result.metadata.id == child.metadata.id);
    BOOST_CHECK_EQUAL(used(f, SpaceQuota{ f.personal->id }), before + 2);
    {
        auto r = take(store(f).beginBrowseRead());
        auto path = take(r->nodes().findActiveDirectoryPath(f.personal->id, *result.metadata.parentId));
        BOOST_REQUIRE_EQUAL(path.size(), 3);
        BOOST_CHECK_EQUAL(path[1].name, "a");
        BOOST_CHECK_EQUAL(path[2].name, "b");
        error(r->trashPaths().originalPath(t.entry.id), ErrorCode::NotFound);
    }
    error(s.execute(*f.admin, restore(t)), ErrorCode::NotFound);
}

// 恢复遇到重名、文件挡路或额度不足时应保留回收证据。
BOOST_AUTO_TEST_CASE(restore_conflict_file_obstacle_and_quota_failure_leave_evidence) {
    Fixture f;
    auto a = f.mkdir(*f.admin, *f.personal, f.personal->rootNodeId, "a");
    auto b = f.mkdir(*f.admin, *f.personal, a.metadata.id, "b");
    auto child = f.mkdir(*f.admin, *f.personal, b.metadata.id, "child");
    auto t = take(f.service().execute(*f.admin, TrashNodeCommand{ child.metadata.id, tag(child) }));
    auto s = service(f);
    auto collision = f.mkdir(*f.admin, *f.personal, b.metadata.id, "child");
    error(s.execute(*f.admin, restore(t)), ErrorCode::NameConflict);
    take(f.service().execute(*f.admin, TrashNodeCommand{ a.metadata.id, tag(f.node(a.metadata.id)) }));
    auto file = f.publish(f.createUpload(f.personal->rootNodeId, "a"));
    error(s.execute(*f.admin, restore(t)), ErrorCode::ParentNotDirectory);
    auto fileNode = f.node(*file.resultNodeId);
    take(f.service().execute(*f.admin, TrashNodeCommand{ fileNode.metadata.id, tag(fileNode) }));
    f.createUpload(f.personal->rootNodeId, "reserved");
    auto before = used(f, SpaceQuota{ f.personal->id });
    {
        auto tx = take(store(f).beginBrowseWrite());
        auto quota = take(tx->quotas().get(SpaceQuota{ f.personal->id }));
        BOOST_CHECK_EQUAL(quota.state.reserved.nodes.value(), 1);
        // 允许补建第一个祖先，但第二个应失败；失败必须连第一个一起回滚。
        take(tx->quotas().setLimit(SpaceQuota{ f.personal->id }, quota.revision,
                                   { quota.state.limit.bytes, NodeCount::from(before + quota.state.reserved.nodes.value() + 1).value() }));
        BOOST_REQUIRE(tx->commit());
    }
    error(s.execute(*f.admin, restore(t)), ErrorCode::QuotaExceeded);
    BOOST_CHECK(take(s.execute(*f.admin, children(*f.personal, f.personal->rootNodeId))).items.empty());
    auto stale = restore(t);
    std::get<TrashCondition>(stale.expected).revision = Revision::from(2).value();
    error(s.execute(*f.admin, stale), ErrorCode::PreconditionFailed);
    BOOST_CHECK_EQUAL(used(f, SpaceQuota{ f.personal->id }), before);
    BOOST_CHECK_EQUAL(take(s.execute(*f.admin, GetHistoricalTrashCommand{ t.entry.id })).originalPath.display(), "/a/b/child");
    (void)collision;
}

// 隐藏审计失败回滚，提交结果未知时不再次隐藏。
BOOST_AUTO_TEST_CASE(hide_audit_failure_rolls_back_and_unknown_commit_is_not_retried) {
    Fixture f;
    auto u = f.publish(f.createUpload(f.personal->rootNodeId, "file"));
    anof::testing::browse::FaultStore faulty(store(f));
    BrowseService s(faulty, *f.resources.clock, *f.resources.nodeIds);
    faulty.auditFailure = true;
    error(s.execute(*f.admin, HideUploadHistoryCommand{ u.id }), ErrorCode::InternalError);
    BOOST_CHECK_EQUAL(faulty.commits, 0);
    BOOST_CHECK(!take(service(f).execute(*f.admin, GetUploadHistoryCommand{ u.id })).visibility.hiddenAt);
    faulty.auditFailure = false;
    faulty.unknownCommit = true;
    error(s.execute(*f.admin, HideUploadHistoryCommand{ u.id }), ErrorCode::CommitOutcomeUnknown);
    BOOST_CHECK_EQUAL(faulty.commits, 1);
    auto hidden = take(service(f).execute(*f.admin, GetUploadHistoryCommand{ u.id })).visibility.hiddenAt;
    BOOST_REQUIRE(hidden);
    faulty.unknownCommit = false;
    BOOST_CHECK(take(s.execute(*f.admin, HideUploadHistoryCommand{ u.id })).hiddenAt == hidden);
    BOOST_CHECK_EQUAL(faulty.hiddenAudits, 2);  // 一次回滚，一次成功；重复请求无审计。
}

// 恢复审计失败须连同新建祖先回滚，丢失提交确认后保留实际结果。
BOOST_AUTO_TEST_CASE(restore_audit_failure_rolls_back_ancestors_and_unknown_preserves_result) {
    Fixture f;
    auto a = f.mkdir(*f.admin, *f.personal, f.personal->rootNodeId, "a");
    auto b = f.mkdir(*f.admin, *f.personal, a.metadata.id, "b");
    auto t = take(f.service().execute(*f.admin, TrashNodeCommand{ b.metadata.id, tag(b) }));
    take(f.service().execute(*f.admin, UpdateNodeCommand{ a.metadata.id, tag(f.node(a.metadata.id)), {}, "renamed" }));
    const auto before = used(f, SpaceQuota{ f.personal->id });
    anof::testing::browse::FaultStore faulty(store(f));
    BrowseService s(faulty, *f.resources.clock, *f.resources.nodeIds);
    faulty.auditFailure = true;
    error(s.execute(*f.admin, restore(t)), ErrorCode::InternalError);
    BOOST_CHECK_EQUAL(faulty.commits, 0);
    BOOST_CHECK_EQUAL(used(f, SpaceQuota{ f.personal->id }), before);
    BOOST_CHECK_EQUAL(take(service(f).execute(*f.admin, children(*f.personal, f.personal->rootNodeId))).items.size(), 1);
    take(service(f).execute(*f.admin, GetHistoricalTrashCommand{ t.entry.id }));
    faulty.auditFailure = false;
    faulty.unknownCommit = true;
    error(s.execute(*f.admin, restore(t)), ErrorCode::CommitOutcomeUnknown);
    BOOST_CHECK_EQUAL(faulty.commits, 1);
    BOOST_CHECK_EQUAL(used(f, SpaceQuota{ f.personal->id }), before + 1);
    BOOST_CHECK_EQUAL(f.node(b.metadata.id).metadata.name, "b");
    error(service(f).execute(*f.admin, GetHistoricalTrashCommand{ t.entry.id }), ErrorCode::NotFound);
}

// 公共目录恢复时新建祖先计入恢复者的贡献额度。
BOOST_AUTO_TEST_CASE(public_restore_charges_new_ancestors_to_restoring_actor) {
    Fixture f;
    auto member = f.member("alice");
    auto a = f.mkdir(member, *f.common, f.common->rootNodeId, "a");
    auto b = f.mkdir(member, *f.common, a.metadata.id, "b");
    auto t = take(f.service().execute(member, TrashNodeCommand{ b.metadata.id, tag(b) }));
    take(f.service().execute(member, UpdateNodeCommand{ a.metadata.id, tag(f.node(a.metadata.id)), {}, "renamed" }));
    UserId admin = [&] {auto r=take(store(f).beginBrowseRead());return take(r->authorization().requireActiveSession(f.admin->credential,f.resources.clock->now())).userId; }();
    const auto before = used(f, PublicContributionQuota{ f.common->id, admin });
    auto result = take(service(f).execute(*f.admin, restore(t)));
    BOOST_CHECK(result.metadata.createdBy == b.metadata.createdBy);
    BOOST_CHECK_EQUAL(used(f, PublicContributionQuota{ f.common->id, admin }), before + 1);
    BOOST_CHECK(f.node(*result.metadata.parentId).metadata.createdBy == admin);
}

// 长路径触及响应预算时提前分页，下一页不能漏掉未返回项。
BOOST_AUTO_TEST_CASE(long_paths_stop_before_response_budget_without_skipping_rows) {
    Fixture f;
    auto parent = f.personal->rootNodeId;
    for (int i = 0; i < 75; ++i) parent = f.mkdir(*f.admin, *f.personal, parent, std::string(255, 'x')).metadata.id;
    std::vector<UploadId> ids;
    for (int i = 0; i < 6; ++i) ids.push_back(f.createUpload(parent, "file-" + std::to_string(i)).id);
    BrowseUploadsCommand c{ kUploadOrder, PageSize::from(100).value(), {} };
    auto first = take(service(f).execute(*f.admin, c));
    BOOST_REQUIRE(first.next);
    BOOST_CHECK(first.items.size() < ids.size());
    std::vector<UploadId> seen;
    for (const auto& view : first.items) seen.push_back(view.upload.id);
    c.after = first.next;
    auto second = take(service(f).execute(*f.admin, c));
    BOOST_CHECK(!second.next);
    for (const auto& view : second.items) seen.push_back(view.upload.id);
    std::sort(ids.begin(), ids.end());
    std::sort(seen.begin(), seen.end());
    BOOST_CHECK(ids == seen);
    std::vector<TrashId> trashIds, returned;
    for (int i = 0; i < 6; ++i) {
        auto leaf = f.mkdir(*f.admin, *f.personal, parent, "trash-" + std::to_string(i));
        trashIds.push_back(take(f.service().execute(*f.admin, TrashNodeCommand{ leaf.metadata.id, tag(leaf) })).entry.id);
    }
    BrowseTrashCommand trashCommand{ { kTrashOrder, PageSize::from(100).value(), {} }, f.personal->id, {} };
    auto page = take(service(f).execute(*f.admin, trashCommand));
    BOOST_REQUIRE(page.next);
    BOOST_CHECK(page.items.size() < trashIds.size());
    for (const auto& item : page.items) returned.push_back(item.entry.id);
    trashCommand.after = page.next;
    page = take(service(f).execute(*f.admin, trashCommand));
    BOOST_CHECK(!page.next);
    for (const auto& item : page.items) returned.push_back(item.entry.id);
    std::sort(trashIds.begin(), trashIds.end());
    std::sort(returned.begin(), returned.end());
    BOOST_CHECK(trashIds == returned);
}

// 备份恢复后检查原回收路径仍可用，上传责任按副本规则处理。
BOOST_AUTO_TEST_CASE(current_format_fsck_backup_restore_preserves_trash_paths_and_normalizes_uploads) {
    Fixture f;
    char pattern[] = "/tmp/anof-browse-maintenance-XXXXXX";
    const auto* temp = mkdtemp(pattern);
    BOOST_REQUIRE(temp);
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    } cleanup{ temp };
    const auto work = cleanup.path;
    auto directory = f.mkdir(*f.admin, *f.personal, f.personal->rootNodeId, "kept-path");
    auto trash = take(f.service().execute(*f.admin, TrashNodeCommand{ directory.metadata.id, tag(directory) }));
    auto u = f.createUpload(f.personal->rootNodeId, "cancelled");
    u = take(f.uploads().cancel(*f.admin, u.id));
    u = take(f.uploads().confirmCleanup(u.id, u.generation));
    auto hidden = take(service(f).execute(*f.admin, HideUploadHistoryCommand{ u.id }));
    f.resources = {};
    std::atomic<bool> cancelled{ false };
    MaintenanceContext call{ u.clientUploadId, cancelled };
    runtime::InstanceMaintenance maintenance;
    auto inspection = maintenance.inspect(call, { f.root, work, InspectionMode::Quick, true });
    BOOST_REQUIRE_MESSAGE(inspection, "FSCK failed");
    BOOST_CHECK(inspection.value().report.status() == MaintenanceReportStatus::Healthy);
    BOOST_REQUIRE(inspection.value().plan);
    BOOST_CHECK_EQUAL(inspection.value().plan->schemaVersion, kInstanceSchemaVersion);
    BOOST_CHECK_EQUAL(inspection.value().plan->formatVersion, kInstanceFormatVersion);
    auto config = maintenance.configuration(call, f.root);
    BOOST_REQUIRE(config);
    auto backup = maintenance.backup(call, { f.root, work / "backup", work, false });
    BOOST_REQUIRE_MESSAGE(backup, "backup failed");
    BOOST_CHECK_EQUAL(backup.value().manifest.schemaVersion, kInstanceSchemaVersion);
    BOOST_CHECK_EQUAL(backup.value().manifest.formatVersion, kInstanceFormatVersion);
    auto restored = maintenance.restore(call, { work / "backup", work / "restored", config.value() });
    BOOST_REQUIRE_MESSAGE(restored, "restore failed");
    auto verified = maintenance.inspect(call, { work / "restored", work, InspectionMode::Full, true });
    BOOST_REQUIRE(verified);
    BOOST_CHECK(verified.value().report.status() == MaintenanceReportStatus::Healthy);
    auto resources = take(runtime::makeInstanceMetadataResources(work / "restored/.anof/metadata.sqlite3"));
    auto read = take(dynamic_cast<BrowseMetadataStore&>(*resources.metadata).beginBrowseRead());
    BOOST_CHECK_EQUAL(take(read->trashPaths().originalPath(trash.entry.id)).display(), "/kept-path");
    BOOST_CHECK(!take(read->uploads().find(u.id)));  // 备份仍排除上传记录及其从属隐藏证据。
    read.reset();
    resources = {};
    f.reopen();
    BOOST_CHECK(take(service(f).execute(*f.admin, GetUploadHistoryCommand{ u.id })).visibility.hiddenAt == hidden.hiddenAt);
}
