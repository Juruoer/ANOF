// 核对各类列表的排序续页、授权预算和回收站路径证据。

#include <anof/application/ports/HistoryDeletion.h>

#include "PlainContentFixture.h"
#include "PlainUploadFixture.h"
#define BOOST_TEST_MODULE SqliteBrowse
#include <anof/infrastructure/persistence/sqlite/SqliteBrowseSchema.h>
#include <anof/infrastructure/persistence/sqlite/SqliteMetadataStore.h>
#include <anof/infrastructure/persistence/sqlite/SqliteValue.h>
#include <anof/infrastructure/persistence/sqlite/tests/BrowseFixture.h>
#include <anof/infrastructure/persistence/sqlite/tests/SqliteFaultVfs.h>
#include <sqlite3.h>

#include <algorithm>
#include <set>

using namespace anof;
using namespace anof::infrastructure::sqlite;
using namespace anof::infrastructure::sqlite::testing;
namespace {
template <class T>
void errorIs(const Result<T>& r, ErrorCode code) {
    BOOST_REQUIRE(!r);
    BOOST_CHECK(r.error().code == code);
}
void fileNode(BrowseFixture&, unsigned, std::int64_t);
/// 混合活动与终态上传，供状态排序和历史删除测试使用。
void uploads(BrowseFixture& f) {
    for (unsigned i = 1; i <= 9; ++i) {
        // 终态种子保留完整原始目标；生产插入仍只接受Creating。
        const int state = i <= 5 ? static_cast<int>(i - 1) : i == 6 ? 6
                                                         : i == 7   ? 7
                                                                    : 8;
        f.sql(
            std::string("BEGIN;") +
            "INSERT INTO uploads(id,user_id,client_upload_id,space_id,original_parent_id,original_name,length,"
            "parent_id,name,durable_offset,state,generation,actual_sha256,pending_blob_id,staging_location,created_at,last_progress_at,expires_at,terminal_at,last_error,cancel_requested,cleanup_pending,idle_days,absolute_deadline,forget_after)"
            " VALUES('" +
            browseId<UploadId>(i).toString() + "','" + browseActor().userId.toString() + "','" +
            browseId<OperationId>(i).toString() + "','" + bootstrapId<SpaceId>(3).toString() + "','" +
            bootstrapId<NodeId>(5).toString() + "','name" + std::to_string(i % 3) + "',0,'" +
            bootstrapId<NodeId>(5).toString() + "','name" + std::to_string(i % 3) + "',0," + std::to_string(state) + ",1," +
            (state == 3 || state == 4 ? "'" + std::string(64, 'a') + "'" : "NULL") + "," +
            (state == 4 ? "'" + browseId<BlobId>(90).toString() + "'" : "NULL") + ",0,200,200," +
            std::to_string(uploadExpiry(browseTime(200), browseTime(200)).value().time_since_epoch().count()) + "," +
            (state >= 5 ? "300" : "NULL") + "," + (i == 4 ? "0" : "NULL") + ",0," + (state >= 6 ? "1" : "0") +
            ",7,2592000000200," + (state >= 5 ? "604800000300" : "NULL") + ");" + plainUploadOwners + "COMMIT");
    }
    fileNode(f, 10, 0);
    f.sql(
        "INSERT INTO uploads(id,user_id,client_upload_id,space_id,original_parent_id,original_name,length,parent_id,name,durable_offset,state,generation,actual_sha256,pending_blob_id,staging_location,result_node_id,created_at,last_progress_at,expires_at,terminal_at,cancel_requested,cleanup_pending,idle_days,absolute_deadline,forget_after) "
        "SELECT '" +
        browseId<UploadId>(10).toString() + "',user_id,'" + browseId<OperationId>(10).toString() +
        "',space_id,original_parent_id,original_name,0,parent_id,'completed',0,5,1,'" + std::string(64, 'a') + "','" +
        browseId<BlobId>(10).toString() + "',1,'" + browseId<NodeId>(10).toString() +
        "',created_at,last_progress_at,expires_at,350,0,0,idle_days,absolute_deadline,604800000350 FROM uploads WHERE id='" +
        browseId<UploadId>(6).toString() + "'");
}
void nodes(BrowseFixture& f) {
    for (unsigned i = 1; i <= 6; ++i) {
        const auto node = browseId<NodeId>(i);
        f.sql("INSERT INTO nodes(id,space_id,parent_id,name,kind,created_by,revision,trashed,created_at,updated_at) VALUES('" +
              node.toString() + "','" + bootstrapId<SpaceId>(3).toString() + "','" + bootstrapId<NodeId>(5).toString() +
              "','node" + std::to_string(i) + "',0,'" + browseActor().userId.toString() + "',1,0," + std::to_string(200 + i % 2) + "," + std::to_string(210 + i % 3) + ")");
    }
}
void fileNode(BrowseFixture& f, unsigned i, std::int64_t size) {
    f.sql(plainBlobs(
        "INSERT INTO blobs(content_id,content_format,id,size,sha256,state,created_at,updated_at,revision,charged_bytes) VALUES('" +
        browseId<BlobId>(i).toString() + "',0,'" + browseId<BlobId>(i).toString() + "'," + std::to_string(size) + ",X'" +
        std::string(64, 'a') + "',0,200,200,1," + std::to_string(size) + ")"));
    f.sql("INSERT INTO nodes(id,space_id,parent_id,name,kind,created_by,blob_id,revision,trashed,created_at,updated_at) VALUES('" +
          browseId<NodeId>(i).toString() + "','" + bootstrapId<SpaceId>(3).toString() + "','" + bootstrapId<NodeId>(5).toString() +
          "','node" + std::to_string(i) + "',1,'" + browseActor().userId.toString() + "','" + browseId<BlobId>(i).toString() + "',1,0,200,210)");
}
/// 按独立排序得到期望序列，用小页逐项检查相同键和空值的续查顺序。
template <class Field, class Id, class Item, class Fetch, class Key, class Identity>
void allPages(const std::vector<Item>& input, Field first, Field last, Fetch fetch, Key key, Identity identity, bool infinity = false) {
    for (int field = static_cast<int>(first); field <= static_cast<int>(last); ++field)
        for (auto direction : { SortDirection::Ascending, SortDirection::Descending }) {
            const auto typed = static_cast<Field>(field);
            auto expected = input;
            std::sort(expected.begin(), expected.end(), [&](const auto& a, const auto& b) {
                const ListingKey x = key(typed, a), y = key(typed, b);
                if (x == y) return identity(a) < identity(b);
                if (x.index() == 0 || y.index() == 0) {
                    bool nullFirst = infinity && typed == static_cast<Field>(2) && direction == SortDirection::Descending;
                    return (x.index() == 0) == nullFirst;
                }
                return direction == SortDirection::Ascending ? x < y : y < x;
            });
            ListingWindow<Field, Id> w{ { typed, direction }, PageSize::from(2).value(), {} };
            std::vector<Id> actual;
            for (std::size_t pages = 0;; ++pages) {
                BOOST_REQUIRE(pages <= input.size());
                auto page = fetch(w);
                BOOST_REQUIRE(page);
                for (const auto& item : page.value().items) actual.push_back(identity(item));
                if (!page.value().next) break;
                w.after = page.value().next;
            }
            std::vector<Id> wanted;
            for (const auto& item : expected) wanted.push_back(identity(item));
            BOOST_REQUIRE_EQUAL(actual.size(), wanted.size());
            BOOST_CHECK(actual == wanted);
        }
}
}  // namespace
// 旧布局即使可读也不得通过改写版本号冒充当前格式。
BOOST_AUTO_TEST_CASE(schema_cutover_is_explicit_and_existing_format_is_not_relabelled) {
    BrowseFixture f;
    BOOST_TEST(f.scalar("PRAGMA user_version") == kSqliteSchemaVersion);
    BOOST_TEST(f.scalar("SELECT version FROM schema_info") == kSqliteSchemaVersion);
    BOOST_REQUIRE(verifySqliteSchema(*f.db));
    BOOST_REQUIRE(createSqliteSchema(*f.db));
    auto opened = openSqliteBrowseMetadataStore(f.root / "db", { bootstrapBudget, {} });
    BOOST_REQUIRE(opened);
    BOOST_REQUIRE(openSqliteDriveMetadataStore(f.root / "db", { bootstrapBudget, {} }));
    f.sql("UPDATE schema_info SET version=11");
    errorIs(verifySqliteSchema(*f.db), ErrorCode::IntegrityError);
    errorIs(createSqliteSchema(*f.db), ErrorCode::IntegrityError);
    errorIs(openSqliteBrowseMetadataStore(f.root / "db", { bootstrapBudget, {} }), ErrorCode::IntegrityError);
    BOOST_TEST(f.scalar("SELECT version FROM schema_info") == 11);
}
// 直接子项与名称搜索各排序字段的双向续页均应完整。
BOOST_AUTO_TEST_CASE(children_and_search_sort_every_field_both_directions_over_pages) {
    BrowseFixture f;
    nodes(f);
    fileNode(f, 7, 0);
    fileNode(f, 8, 4);
    auto snapshot = f.read();
    auto first = snapshot->listings().children({ browseActor(),
                                                 bootstrapId<SpaceId>(3),
                                                 bootstrapId<NodeId>(5),
                                                 { kNodeOrder, PageSize::from(20).value(), {} },
                                                 {} });
    BOOST_REQUIRE(first);
    BOOST_TEST(first.value().items.size() == 8);
    auto key = [](NodeSort field, const NodeDetails& n) -> ListingKey {
        switch (field) {
        case NodeSort::Name:
            return n.metadata.name;
        case NodeSort::Kind:
            return std::int64_t(n.content.index());
        case NodeSort::Size:
            if (auto file = std::get_if<FileContentMetadata>(&n.content)) return file->size.value();
            return {};
        case NodeSort::CreatedAt:
            return n.metadata.createdAt.time_since_epoch().count();
        case NodeSort::UpdatedAt:
            return n.metadata.updatedAt.time_since_epoch().count();
        }
        return {};
    };
    const auto id = [](const NodeDetails& n) { return n.metadata.id; };
    allPages<NodeSort, NodeId>(
        first.value().items, NodeSort::Name, NodeSort::UpdatedAt,
        [&](NodeWindow w) {
            return snapshot->listings().children({ browseActor(), bootstrapId<SpaceId>(3), bootstrapId<NodeId>(5), w, {} });
        },
        key, id, true);
    allPages<NodeSort, NodeId>(
        first.value().items, NodeSort::Name, NodeSort::UpdatedAt,
        [&](NodeWindow w) {
            return snapshot->listings().search(
                { browseActor(), bootstrapId<SpaceId>(3), SearchText::parse("node").value(), w, {} });
        },
        key, id, true);
}
// 上传历史排序和个人可见性不能改变权威查询，删除须同时审计。
BOOST_AUTO_TEST_CASE(upload_fields_visibility_authoritative_lookup_and_atomic_audit) {
    BrowseFixture f;
    uploads(f);
    {
        auto tx = f.write();
        BOOST_REQUIRE(dynamic_cast<UploadDeletionRepository&>(tx->uploads()).deleteHistory(browseActor().userId, browseId<UploadId>(6), browseId<RequestId>(1), browseTime(400)));
        // 析构回滚删除与审计。
    }
    BOOST_TEST(f.scalar("SELECT count(*) FROM upload_deletions") == 0);
    BOOST_TEST(f.scalar("SELECT count(*) FROM browse_audit_events") == 0);
    {
        auto tx = f.write();
        BOOST_REQUIRE(dynamic_cast<UploadDeletionRepository&>(tx->uploads()).deleteHistory(browseActor().userId, browseId<UploadId>(6), browseId<RequestId>(1), browseTime(400)));
        BOOST_REQUIRE(tx->commit());
    }
    f.reconnect();
    auto snapshot = f.read();
    auto direct = snapshot->uploads().find(browseId<UploadId>(6));
    BOOST_REQUIRE(direct && direct.value());
    BOOST_TEST(direct.value()->generation.value() == 1);
    BOOST_TEST(direct.value()->cleanupPending);
    auto byKey = snapshot->uploads().findByClientId(browseActor().userId, browseId<OperationId>(6));
    BOOST_REQUIRE(byKey && !byKey.value());
    auto first = snapshot->listings().uploads({ browseActor(), { kUploadOrder, PageSize::from(20).value(), {} }, {} });
    BOOST_REQUIRE(first);
    BOOST_TEST(first.value().items.size() == 9);
    allPages<UploadSort, UploadId>(
        first.value().items, UploadSort::Name, UploadSort::CompletedAt,
        [&](UploadWindow w) { return snapshot->listings().uploads({ browseActor(), w, {} }); },
        [](UploadSort field, const Upload& u) -> ListingKey {
            switch (field) {
            case UploadSort::Name:
                return u.target.name;
            case UploadSort::Size:
                return u.original.length.value();
            case UploadSort::Status:
                return std::int64_t(uploadStatusRank(u.state, bool(u.lastError)).value());
            case UploadSort::CreatedAt:
                return u.createdAt.time_since_epoch().count();
            case UploadSort::CompletedAt:
                if (u.state == UploadState::Completed) return u.terminalAt->time_since_epoch().count();
                return {};
            }
            return {};
        },
        [](const Upload& u) { return u.id; });
}
// 拒绝删除他人记录和活动上传，处理时钟回拨。
BOOST_AUTO_TEST_CASE(deletion_checks_ownership_state_and_clock_rollback) {
    BrowseFixture f;
    uploads(f);
    for (unsigned scenario = 0; scenario < 3; ++scenario) {
        auto tx = f.write();
        if (scenario == 0) errorIs(dynamic_cast<UploadDeletionRepository&>(tx->uploads()).deleteHistory(browseId<UserId>(99), browseId<UploadId>(6), browseId<RequestId>(1), browseTime(400)), ErrorCode::NotFound);
        if (scenario == 1)
            errorIs(dynamic_cast<UploadDeletionRepository&>(tx->uploads()).deleteHistory(browseActor().userId, browseId<UploadId>(4), browseId<RequestId>(1), browseTime(400)),
                    ErrorCode::UploadStateConflict);
        if (scenario == 2) {
            // 时钟回拨时，删除时间不能早于上传终态。
            auto& repo = dynamic_cast<UploadDeletionRepository&>(tx->uploads());
            BOOST_REQUIRE(repo.deleteHistory(browseActor().userId, browseId<UploadId>(6), browseId<RequestId>(1), browseTime(299)));
            auto record = repo.deletionById(browseActor().userId, browseId<UploadId>(6));
            BOOST_REQUIRE(record && record.value() && record.value()->deletedAt == browseTime(300));
            continue;
        }
        BOOST_CHECK(!tx->commit());
    }
}
// 列表读取共用快照，查询预算和进度回调不能影响后续事务。
BOOST_AUTO_TEST_CASE(snapshot_single_transaction_budget_and_handler_cleanup) {
    BrowseFixture f;
    nodes(f);
    auto snap = f.read();
    auto first = snap->listings().children({ browseActor(),
                                             bootstrapId<SpaceId>(3),
                                             bootstrapId<NodeId>(5),
                                             { kNodeOrder, PageSize::from(20).value(), {} },
                                             {} });
    BOOST_REQUIRE(first);
    BOOST_CHECK(!f.store->beginBrowseWrite());
    f.sql("UPDATE nodes SET name='changed' WHERE id='" + browseId<NodeId>(1).toString() + "'");
    auto again = snap->nodes().find(browseId<NodeId>(1));
    BOOST_REQUIRE(again && again.value());
    BOOST_TEST(again.value()->metadata.name == "node1");
    QueryBudget budget;
    budget.candidates = 2;
    errorIs(snap->listings().search({ browseActor(),
                                      bootstrapId<SpaceId>(3),
                                      SearchText::parse("absent").value(),
                                      { kNodeOrder, PageSize::from(2).value(), {} },
                                      budget }),
            ErrorCode::QueryLimitExceeded);
    snap.reset();
    auto next = f.read();
    BOOST_REQUIRE(next->listings().children({ browseActor(),
                                              bootstrapId<SpaceId>(3),
                                              bootstrapId<NodeId>(5),
                                              { kNodeOrder, PageSize::from(20).value(), {} },
                                              {} }));
}

// 用固定时点核对账户和邀请各字段的等级、空值与排序。
BOOST_AUTO_TEST_CASE(user_and_invite_all_fields_ranks_nulls_and_fixed_time) {
    BrowseFixture f;
    for (unsigned i = 1; i <= 5; ++i) {
        auto tx = f.write();
        auto hash = EncodedPasswordHash::parse(
            "$argon2id$v=19$m=8192,t=1,p=1$AAAAAAAAAAAAAAAAAAAAAA$AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA",
            bootstrapBudget);
        BOOST_REQUIRE(hash);
        BOOST_REQUIRE(tx->users().insert({ { browseId<UserId>(i),
                                             LoginName::parse("user" + std::to_string(i)).value(),
                                             DisplayName::parse("name" + std::to_string(i % 2)).value(),
                                             UserRole::Member,
                                             true,
                                             {},
                                             {},
                                             browseTime(200 + i % 2),
                                             browseTime(200 + i % 2) },
                                           std::move(hash).value(),
                                           {} }));
        BOOST_REQUIRE(tx->commit());
    }
    f.sql("UPDATE users SET enabled=0 WHERE id='" + browseId<UserId>(2).toString() + "'");
    for (unsigned i = 1; i <= 6; ++i) {
        f.sql("INSERT INTO invites(id,token_hash,created_by,created_at,expires_at,max_uses,used_count,revoked_at,sealed_token) VALUES('" +
              browseId<InviteId>(i).toString() + "',X'" + std::string(62, '0') + "0" + std::to_string(i) + "','" +
              browseActor().userId.toString() + "',100," + std::to_string(i % 2 ? 300 : 400) + ",2,0,NULL,CAST(x'01'||zeroblob(95) AS BLOB))");
        f.sql("UPDATE invites SET used_count=" + std::to_string(i % 3) + ",revoked_at=" + (i >= 5 ? "200" : "NULL") +
              " WHERE id='" + browseId<InviteId>(i).toString() + "'");
    }
    f.sql("DELETE FROM invites WHERE id='" + browseId<InviteId>(3).toString() + "'");
    auto snap = f.read();
    auto users = snap->listings().users({ browseActor(), { kUserOrder, PageSize::from(20).value(), {} }, {} });
    BOOST_REQUIRE(users);
    allPages<UserSort, UserId>(
        users.value().items, UserSort::Login, UserSort::CreatedAt,
        [&](UserWindow w) { return snap->listings().users({ browseActor(), w, {} }); },
        [](UserSort field, const UserProfile& u) -> ListingKey {
            switch (field) {
            case UserSort::Login:
                return u.login.value();
            case UserSort::DisplayName:
                return u.displayName.value();
            case UserSort::Role:
                return userRoleRank(u.role).value();
            case UserSort::Status:
                return userStatusRank(u.enabled);
            case UserSort::CreatedAt:
                return u.createdAt.time_since_epoch().count();
            }
            return {};
        },
        [](const UserProfile& u) { return u.id; });
    for (auto time : { browseTime(299), browseTime(300), browseTime(301) }) {
        auto first = snap->listings().invites({ browseActor(), { kInviteOrder, PageSize::from(20).value(), {} }, time, {} });
        BOOST_REQUIRE(first);
        BOOST_REQUIRE_EQUAL(first.value().items.size(), 5U);
        for (const auto& item : first.value().items) BOOST_CHECK(item.id != browseId<InviteId>(3));
        allPages<InviteSort, InviteId>(
            first.value().items, InviteSort::Status, InviteSort::RevokedAt,
            [&](InviteWindow w) { return snap->listings().invites({ browseActor(), w, time, {} }); },
            [&](InviteSort field, const InviteInfo& i) -> ListingKey {
                switch (field) {
                case InviteSort::Status:
                    return std::int64_t(inviteStatusRank(i, time));
                case InviteSort::UsedCount:
                    return i.usedCount.value();
                case InviteSort::MaxUses:
                    return i.maxUses.value();
                case InviteSort::CreatedAt:
                    return i.createdAt.time_since_epoch().count();
                case InviteSort::ExpiresAt:
                    return i.expiresAt.time_since_epoch().count();
                case InviteSort::RevokedAt:
                    if (i.revokedAt) return i.revokedAt->time_since_epoch().count();
                    return {};
                }
                return {};
            },
            [](const InviteInfo& i) { return i.id; });
    }
}
// 原路径只写一次，缺失证据时回收站事务不能提交。
BOOST_AUTO_TEST_CASE(trash_paths_are_immutable_transactional_and_required_before_commit) {
    BrowseFixture f;
    nodes(f);
    for (unsigned i = 1; i <= 6; ++i) {
        auto tx = f.write();
        auto tree = tx->tree().activeSubtree(browseId<NodeId>(i), {});
        BOOST_REQUIRE(tree);
        auto n = tree.value().members.front().node.metadata;
        TrashEntry entry{ browseId<TrashId>(i),
                          n.spaceId,
                          n.id,
                          *n.parentId,
                          n.name,
                          NodeKind::Directory,
                          browseActor().userId,
                          browseTime(400),
                          trashExpiry(browseTime(400)).value(),
                          {},
                          NodeCount::from(1).value(),
                          {},
                          browseActor().userId };
        BOOST_REQUIRE(tx->trash().insert(entry));
        BOOST_REQUIRE(tx->tree().detach(tree.value(), { n.id, n.revision }, entry));
        if (i == 1) {
            errorIs(tx->commit(), ErrorCode::IntegrityError);
            tx = f.write();
            BOOST_REQUIRE(tx->trash().insert(entry));
            BOOST_REQUIRE(tx->tree().detach(tree.value(), { n.id, n.revision }, entry));
        }
        BOOST_REQUIRE(tx->trashPaths().insert(entry.id, SpacePath::parse({ "ancestor", n.name }).value()));
        BOOST_REQUIRE(tx->commit());
    }
    f.reconnect();
    {
        auto snap = f.read();
        auto path = snap->trashPaths().originalPath(browseId<TrashId>(1));
        BOOST_REQUIRE(path);
        BOOST_TEST(path.value().segments().front() == "ancestor");
        auto first = snap->listings().trash({ browseActor(), bootstrapId<SpaceId>(3), {}, { kTrashOrder, PageSize::from(20).value(), {} }, {} });
        BOOST_REQUIRE(first);
        allPages<TrashSort, TrashId>(
            first.value().items, TrashSort::Name, TrashSort::ExpiresAt,
            [&](TrashWindow w) { return snap->listings().trash({ browseActor(), bootstrapId<SpaceId>(3), {}, w, {} }); },
            [](TrashSort field, const TrashEntry& e) -> ListingKey {
                switch (field) {
                case TrashSort::Name:
                    return e.originalName;
                case TrashSort::Kind:
                    return std::int64_t(e.kind);
                case TrashSort::Size:
                    return e.logicalBytes.value();
                case TrashSort::DeletedAt:
                    return e.deletedAt.time_since_epoch().count();
                case TrashSort::ExpiresAt:
                    return e.expiresAt.time_since_epoch().count();
                }
                return {};
            },
            [](const TrashEntry& e) { return e.id; });
    }
    {
        auto tx = f.write();
        BOOST_CHECK(!tx->trashPaths().insert(browseId<TrashId>(1), SpacePath::parse({ "other", "node1" }).value()));
        BOOST_CHECK(!tx->commit());
    }
    BOOST_REQUIRE(verifySqliteSchema(*f.db));
    f.sql("DELETE FROM trash_paths WHERE trash_id='" + browseId<TrashId>(1).toString() + "'");
    errorIs(verifySqliteSchema(*f.db), ErrorCode::IntegrityError);
    errorIs(createSqliteSchema(*f.db), ErrorCode::IntegrityError);
    auto snap = f.read();
    errorIs(snap->trashPaths().originalPath(browseId<TrashId>(1)), ErrorCode::IntegrityError);
}

// 待清理行保留至清理确认，防重键另按期限释放。
BOOST_AUTO_TEST_CASE(deletion_evidence_outlives_pending_cleanup) {
    BrowseFixture f;
    uploads(f);
    {
        auto tx = f.write();
        BOOST_REQUIRE(dynamic_cast<UploadDeletionRepository&>(tx->uploads()).deleteHistory(browseActor().userId, browseId<UploadId>(6), browseId<RequestId>(1), browseTime(400)));
        BOOST_REQUIRE(tx->commit());
    }
    {
        auto tx = f.write();
        BOOST_CHECK(!tx->uploads().eraseTerminal(browseId<UploadId>(6), {}, browseTime(300 + 8LL * 86400 * 1000000)));
    }
    BOOST_TEST(f.scalar("SELECT count(*) FROM upload_deletions") == 1);
    {
        auto tx = f.write();
        auto u = tx->uploads().find(browseId<UploadId>(6));
        BOOST_REQUIRE(u && u.value());
        auto cleaned = *u.value();
        cleaned.cleanupPending = false;
        cleaned.generation = cleaned.generation.add(1).value();
        BOOST_REQUIRE(dynamic_cast<ContentRepository&>(*tx).releaseContent(cleaned.id, u.value()->generation));
        BOOST_REQUIRE(tx->uploads().replace(cleaned.id, { u.value()->state, u.value()->generation, u.value()->durableOffset }, cleaned));
        BOOST_REQUIRE(tx->commit());
    }
    {
        auto tx = f.write();
        auto& repo = dynamic_cast<UploadDeletionRepository&>(tx->uploads());
        auto removed = repo.pruneDeleted(browseTime(300 + 8LL * 86400 * 1000000), PageSize{});
        BOOST_REQUIRE(removed && removed.value() == 1);
        BOOST_REQUIRE(tx->commit());
    }
    BOOST_TEST(f.scalar("SELECT count(*) FROM upload_deletions") == 0);
    BOOST_REQUIRE(verifySqliteSchema(*f.db));
    BOOST_CHECK(!f.db->execute("INSERT INTO upload_deletions SELECT id,user_id,client_upload_id,400,500 FROM uploads WHERE state<5"));
}
// 按名称排序的计划应实际命中活动名称索引。
BOOST_AUTO_TEST_CASE(sorted_query_plan_uses_name_index) {
    BrowseFixture f;
    nodes(f);
    auto q = SqliteStatement::prepare(*f.db,
                                      "EXPLAIN QUERY PLAN SELECT id FROM nodes WHERE space_id=?1 AND trashed=0 AND trash_entry_id IS NULL AND parent_id IS NOT NULL ORDER BY name COLLATE BINARY,id LIMIT 3");
    BOOST_REQUIRE(q);
    BOOST_REQUIRE(q.value()->bindText(1, bootstrapId<SpaceId>(3).toString()));
    bool index = false;
    for (;;) {
        auto row = q.value()->step();
        BOOST_REQUIRE(row);
        if (!row.value()) break;
        auto detail = q.value()->text(3);
        BOOST_REQUIRE(detail);
        BOOST_TEST_MESSAGE(detail.value());
        if (detail.value().find("nodes_search") != std::string::npos) index = true;
    }
    BOOST_TEST(index);
}
// 越权主体不能借私有空间和管理列表读取数据。
BOOST_AUTO_TEST_CASE(private_space_and_admin_lists_reject_unauthorized_principals) {
    BrowseFixture f;
    const Principal other{ browseId<UserId>(90), UserRole::Member, {} };
    {
        auto snap = f.read();
        errorIs(snap->listings().children({ other,
                                            bootstrapId<SpaceId>(4),
                                            bootstrapId<NodeId>(6),
                                            { kNodeOrder, PageSize::from(2).value(), {} },
                                            {} }),
                ErrorCode::NotFound);
    }
    {
        auto snap = f.read();
        errorIs(snap->listings().users({ other, { kUserOrder, PageSize::from(2).value(), {} }, {} }), ErrorCode::Forbidden);
    }
    {
        auto snap = f.read();
        errorIs(snap->listings().invites({ other, { kInviteOrder, PageSize::from(2).value(), {} }, browseTime(200), {} }), ErrorCode::Forbidden);
    }
}

// 提交结果未知后重开，历史删除与审计仍是同一结果。
BOOST_AUTO_TEST_CASE(deletion_and_audit_remain_atomic_after_uncertain_wal_commit) {
    for (auto failure : { SqliteFaultVfs::Failure::WalWrite, SqliteFaultVfs::Failure::WalSync }) {
        SqliteFaultVfs vfs;
        BrowseFixture f;
        uploads(f);
        {
            auto tx = f.write();
            BOOST_REQUIRE(dynamic_cast<UploadDeletionRepository&>(tx->uploads()).deleteHistory(browseActor().userId, browseId<UploadId>(6), browseId<RequestId>(1), browseTime(400)));
            vfs.arm(failure);
            auto committed = tx->commit();
            BOOST_REQUIRE(vfs.triggered());
            BOOST_REQUIRE(!committed);
            BOOST_CHECK(committed.error().code == ErrorCode::CommitOutcomeUnknown || committed.error().code == ErrorCode::InternalError);
        }
        f.reconnect();
        BOOST_TEST(f.scalar("SELECT count(*) FROM upload_deletions") == f.scalar("SELECT count(*) FROM browse_audit_events"));
    }
}
// 恢复路径检查必须识别同名文件阻挡，并拒绝重复名称。
BOOST_AUTO_TEST_CASE(active_child_includes_file_blockers_and_duplicate_names_fail) {
    BrowseFixture f;
    nodes(f);
    fileNode(f, 7, 1);
    {
        auto snap = f.read();
        auto child = snap->trashPaths().activeChild(bootstrapId<SpaceId>(3), bootstrapId<NodeId>(5), "node7");
        BOOST_REQUIRE(child && child.value());
        BOOST_TEST(std::holds_alternative<FileContentMetadata>(child.value()->content));
        auto absent = snap->trashPaths().activeChild(bootstrapId<SpaceId>(3), bootstrapId<NodeId>(5), "missing");
        BOOST_REQUIRE(absent && !absent.value());
    }
    BOOST_CHECK(!f.db->execute("UPDATE nodes SET name='node7' WHERE id='" + browseId<NodeId>(1).toString() + "'"));
}
// 数据库副本应保留历史可见性，同时拒绝已损坏的关联证据。
BOOST_AUTO_TEST_CASE(snapshot_database_copy_preserves_visibility_and_rejects_corrupt_evidence) {
    BrowseFixture f;
    uploads(f);
    {
        auto tx = f.write();
        BOOST_REQUIRE(dynamic_cast<UploadDeletionRepository&>(tx->uploads()).deleteHistory(browseActor().userId, browseId<UploadId>(6), browseId<RequestId>(1), browseTime(400)));
        BOOST_REQUIRE(tx->commit());
    }
    auto copy = SqliteConnection::open(f.root / "copy", {}, SqliteOpenMode::Create);
    BOOST_REQUIRE(copy);
    auto* backup = sqlite3_backup_init(copy.value()->handle(), "main", f.db->handle(), "main");
    BOOST_REQUIRE(backup);
    BOOST_REQUIRE_EQUAL(sqlite3_backup_step(backup, -1), SQLITE_DONE);
    BOOST_REQUIRE_EQUAL(sqlite3_backup_finish(backup), SQLITE_OK);
    BOOST_REQUIRE(verifySqliteSchema(*copy.value()));
    BOOST_REQUIRE(copy.value()->execute("DROP TRIGGER immutable_upload_deletion; UPDATE upload_deletions SET deleted_at=0"));
    errorIs(verifySqliteSchema(*copy.value()), ErrorCode::IntegrityError);
    BOOST_REQUIRE(verifySqliteSchema(*f.db));
}

// 指令预算耗尽中断查询后必须移除进度回调。
BOOST_AUTO_TEST_CASE(instruction_budget_interrupt_removes_progress_handler) {
    BrowseFixture f;
    nodes(f);
    QueryBudget budget;
    budget.instructions = 1;
    {
        auto snap = f.read();
        errorIs(snap->listings().search({ browseActor(),
                                          bootstrapId<SpaceId>(3),
                                          SearchText::parse("node").value(),
                                          { kNodeOrder, PageSize::from(2).value(), {} },
                                          budget }),
                ErrorCode::QueryLimitExceeded);
    }
    auto snap = f.read();
    BOOST_REQUIRE(snap->listings().search({ browseActor(),
                                            bootstrapId<SpaceId>(3),
                                            SearchText::parse("node").value(),
                                            { kNodeOrder, PageSize::from(2).value(), {} },
                                            {} }));
}

// 祖先改名不能改变原路径，恢复完成后路径随条目清除。
BOOST_AUTO_TEST_CASE(ancestor_rename_does_not_change_evidence_and_restore_cascades_paths) {
    BrowseFixture f;
    nodes(f);
    f.sql("UPDATE nodes SET parent_id='" + browseId<NodeId>(1).toString() + "' WHERE id='" + browseId<NodeId>(2).toString() + "'");
    {
        auto tx = f.write();
        auto tree = tx->tree().activeSubtree(browseId<NodeId>(2), {});
        BOOST_REQUIRE(tree);
        const auto& n = tree.value().members.front().node.metadata;
        TrashEntry e{ browseId<TrashId>(2),
                      n.spaceId,
                      n.id,
                      *n.parentId,
                      n.name,
                      NodeKind::Directory,
                      browseActor().userId,
                      browseTime(400),
                      trashExpiry(browseTime(400)).value(),
                      {},
                      NodeCount::from(1).value(),
                      {},
                      browseActor().userId };
        BOOST_REQUIRE(tx->trash().insert(e));
        BOOST_REQUIRE(tx->trashPaths().insert(e.id, SpacePath::parse({ "node1", "node2" }).value()));
        BOOST_REQUIRE(tx->tree().detach(tree.value(), { n.id, n.revision }, e));
        BOOST_REQUIRE(tx->commit());
    }
    f.sql("UPDATE nodes SET name='renamed' WHERE id='" + browseId<NodeId>(1).toString() + "'");
    {
        auto tx = f.write();
        auto path = tx->trashPaths().originalPath(browseId<TrashId>(2));
        BOOST_REQUIRE(path);
        BOOST_TEST(path.value().segments().front() == "node1");
        auto tree = tx->tree().trashSubtree(browseId<TrashId>(2), {});
        BOOST_REQUIRE(tree);
        const auto& n = tree.value().members.front().node.metadata;
        BOOST_REQUIRE(
            tx->tree().restore({ tree.value(), { n.id, n.revision }, bootstrapId<NodeId>(5), "node2", browseTime(500) },
                               { browseId<TrashId>(2), {} }));
        BOOST_REQUIRE(tx->trash().erase({ browseId<TrashId>(2), {} }));
        BOOST_REQUIRE(tx->commit());
    }
    BOOST_TEST(f.scalar("SELECT count(*) FROM trash_paths") == 0);
    BOOST_REQUIRE(verifySqliteSchema(*f.db));
}
