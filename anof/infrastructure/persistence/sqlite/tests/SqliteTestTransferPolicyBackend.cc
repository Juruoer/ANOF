#include <anof/infrastructure/persistence/sqlite/SqliteAuditRetention.h>
#include <anof/infrastructure/persistence/sqlite/SqliteInitializedState.h>
#include <anof/infrastructure/persistence/sqlite/SqliteMetadataStoreInternal.h>
#include <anof/infrastructure/persistence/sqlite/SqliteOfflineUserLimit.h>
#include <anof/infrastructure/persistence/sqlite/SqliteStatement.h>
#include <anof/infrastructure/persistence/sqlite/SqliteValue.h>
#include <anof/infrastructure/persistence/sqlite/internal/MaintenanceSql.h>
#include <anof/infrastructure/persistence/sqlite/internal/UserLimit.h>
#include <anof/infrastructure/persistence/sqlite/tests/DeletionFixture.h>
#include <anof/infrastructure/system/LinuxOfflineInstanceAccess.h>
#include <sqlite3.h>
#include <tests/persistence_contract/TestTransferPolicyBackend.h>

#include "PlainContentFixture.h"
#include "PlainProtection.h"

namespace anof::testing {
namespace {
using namespace infrastructure::sqlite;
using infrastructure::sqlite::testing::bootstrapBudget;
using infrastructure::sqlite::testing::bootstrapId;
using infrastructure::sqlite::testing::bootstrapSeed;
using infrastructure::sqlite::testing::DeletionFixture;
template <typename T>
T take(Result<T> result) {
    BOOST_REQUIRE(result);
    return std::move(result).value();
}
/// 将可空列转换为领域数量，保留策略继承与显式零的差别。
template <typename T>
std::optional<T> optionalQuantity(SqliteStatement& row, int col) {
    if (take(row.isNull(col))) return {};
    return take(readQuantity<T>(row, col));
}
/// 为策略契约提供真实实例和审计故障注入。当前连接由后端持有，回调只在后端存活期间有效。
class Backend final : public TestTransferPolicyBackend {
public:
    DeletionFixture fixture;
    sqlite3* active = nullptr;  // borrowed only while the latest Store lives
    UserId member() const override { return fixture.accounts.member.id; }
    PolicyChangeActor actor() const override {
        return { fixture.accounts.administrator, bootstrapId<RequestId>(15), fixture.accounts.now };
    }
    std::unique_ptr<DriveMetadataStore> connect() override {
        auto db = take(openSqliteDatabase(fixture.database()));
        active = db->handle();
        return std::make_unique<infrastructure::sqlite::detail::MetadataStoreImpl>(std::move(db), bootstrapBudget);
    }
    Backend() {
        auto store = connect();
        auto tx = take(store->beginDriveWrite());
        auto space = fixture.accounts.privateSpace;
        auto source = bootstrapId<NodeId>(11);
        take(tx->nodes().insertDirectory({ source, space, bootstrapId<NodeId>(10), "source", member(), actor().observedAt }));
        take(tx->nodes().insertDirectory({ bootstrapId<NodeId>(12), space, source, "empty", member(), actor().observedAt }));
        QuotaDelta delta{ {}, take(NodeCount::from(2)) };
        BOOST_REQUIRE(tx->quotas().chargeUsed(SpaceQuota{ space }, delta));
        BOOST_REQUIRE(tx->nodeAccounting().chargeUsed(delta.nodes));
        BOOST_REQUIRE(tx->commit());
    }
    /// 生成复用源对象的复制计划，固定每个副本节点身份。
    DirectoryCopyPlan copyPlan() const override {
        auto store = take(openSqliteDriveMetadataStore(fixture.database(), { bootstrapBudget, {} }));
        auto read = take(store->beginDriveRead());
        const auto seed = bootstrapSeed();
        auto source = bootstrapId<NodeId>(11);
        return { take(read->tree().activeSubtree(source, {})), { source, {} }, seed.publicSpaceId, { seed.publicRootId, {} }, "copy", member(), actor().observedAt, { { source, bootstrapId<NodeId>(13) }, { bootstrapId<NodeId>(12), bootstrapId<NodeId>(14) } } };
    }
    std::size_t copyAuditCount() override {
        auto db = take(openSqliteDatabase(fixture.database()));
        auto q = take(SqliteStatement::prepare(*db, "SELECT count(*) FROM drive_audit_events WHERE kind=8"));
        BOOST_REQUIRE(take(q->step()));
        return static_cast<std::size_t>(take(q->integer(0)));
    }
    /// 独立读取策略前后值与版本，核对同一事务的审计结果。
    std::vector<TransferPolicyEvent> policyAudit() override {
        auto db = take(openSqliteDatabase(fixture.database()));
        auto q = take(SqliteStatement::prepare(
            *db,
            "SELECT actor_id,request_id,occurred_at,kind,user_id,old_up,old_down,new_up,new_down,old_revision,new_revision "
            "FROM transfer_policy_audit_events ORDER BY sequence"));
        std::vector<TransferPolicyEvent> out;
        while (take(q->step())) {
            PolicyChangeActor who{ take(readId<UserId>(*q, 0)), take(readId<RequestId>(*q, 1)), take(readTime(*q, 2)) };
            auto oldRev = take(readQuantity<Revision>(*q, 9));
            auto newRev = take(readQuantity<Revision>(*q, 10));
            auto kind = take(q->integer(3));
            if (kind == 0) {
                out.push_back({ who, UploadConcurrencyChanged{
                                         take(readId<UserId>(*q, 4)),
                                         { optionalQuantity<TransferCount>(*q, 5), oldRev },
                                         { optionalQuantity<TransferCount>(*q, 7), newRev } } });
            } else if (kind == 3) {
                out.push_back({ who, DownloadConcurrencyChanged{
                                         take(readId<UserId>(*q, 4)),
                                         { optionalQuantity<TransferCount>(*q, 6), oldRev },
                                         { optionalQuantity<TransferCount>(*q, 8), newRev } } });
            } else {
                RateSetting before{ { optionalQuantity<TransferRate>(*q, 5), optionalQuantity<TransferRate>(*q, 6) }, oldRev };
                RateSetting after{ { optionalQuantity<TransferRate>(*q, 7), optionalQuantity<TransferRate>(*q, 8) }, newRev };
                if (kind == 1)
                    out.push_back({ who, RateDefaultsChanged{ before, after } });
                else
                    out.push_back({ who, UserRatesChanged{ take(readId<UserId>(*q, 4)), before, after } });
            }
        }
        return out;
    }
    bool sawFirstCopyNode = false;
    /// 在首条插入已成功且新节点仍可查时，让第二次插入报告空间不足。
    void failCopyAfterFirstInsert() override {
        BOOST_REQUIRE_EQUAL(sqlite3_create_function(active, "fail_second_insert", 0, SQLITE_UTF8 | SQLITE_INNOCUOUS, &sawFirstCopyNode, [](sqlite3_context* c, int, sqlite3_value**) {
                *static_cast<bool*>(sqlite3_user_data(c)) = true;
                sqlite3_result_error_code(c, SQLITE_FULL); }, nullptr, nullptr), SQLITE_OK);
        BOOST_REQUIRE_EQUAL(sqlite3_exec(active,
                                         "CREATE TEMP TABLE inserted_copy_node(id TEXT PRIMARY KEY);"
                                         "CREATE TEMP TRIGGER copy_fault BEFORE INSERT ON main.nodes "
                                         "WHEN EXISTS(SELECT 1 FROM inserted_copy_node JOIN nodes USING(id)) BEGIN SELECT fail_second_insert(); END;"
                                         "CREATE TEMP TRIGGER remember_copy_node AFTER INSERT ON main.nodes "
                                         "BEGIN INSERT INTO inserted_copy_node VALUES(NEW.id); END",
                                         nullptr, nullptr, nullptr),
                            SQLITE_OK);
    }
    /// 通过一次性日志钩子模拟提交生效后丢失回执。
    void loseNextCommitAcknowledgement() override {
        sqlite3_wal_hook(active, [](void*, sqlite3* db, const char*, int) {
            sqlite3_wal_hook(db, nullptr, nullptr);
            return SQLITE_IOERR; }, nullptr);
    }
};
}  // namespace
std::unique_ptr<TestTransferPolicyBackend> makeTestTransferPolicyBackend() { return std::make_unique<Backend>(); }
}  // namespace anof::testing

namespace anof::testing {
namespace {
/// 在复制之前暂存目标账目，供故障测试验证共同回滚。
void chargeCopy(DriveTransaction& tx, const DirectoryCopyPlan& plan, bool publicSpace) {
    auto delta = take(validateDirectoryCopyPlan(plan)).total;
    BOOST_REQUIRE(tx.quotas().chargeUsed(SpaceQuota{ plan.destinationSpace }, delta));
    if (publicSpace) BOOST_REQUIRE(tx.quotas().chargeUsed(PublicContributionQuota{ plan.destinationSpace, plan.creator }, delta));
    BOOST_REQUIRE(tx.nodeAccounting().chargeUsed(delta.nodes));
}
/// 按实际节点与引用核对持久账目。
void verifyLedger(const Backend& b) {
    auto db = take(openSqliteDatabase(b.fixture.database()));
    bool active = false;
    SqliteTransactionContext c(*db, active);
    BOOST_REQUIRE(c.beginRead());
    BOOST_REQUIRE(maintenance::verifyRecordedAccounting(c));
}
}  // namespace

// 两个连接按版本竞争策略，审计失败不能留下新覆盖。
BOOST_AUTO_TEST_CASE(two_connections_compare_revisions_and_audit_failure_rolls_back_changes) {
    Backend b;
    auto first = b.connect();
    auto second = b.connect();
    auto read = take(second->beginDriveRead());
    auto& reader = dynamic_cast<TransferPolicyReader&>(*read);
    auto original = take(reader.userRates(b.member()));
    const auto rates = TransferRateOverrides{ TransferRate{}, take(TransferRate::from(27)) };
    auto tx = take(first->beginDriveWrite());
    auto change = take(dynamic_cast<TransferPolicyRepository&>(*tx).setUserRates(b.member(), original.revision, rates, b.actor()));
    BOOST_REQUIRE(tx->commit());
    BOOST_CHECK(take(reader.userRates(b.member())).revision == original.revision);
    read.reset();
    auto stale = take(second->beginDriveWrite());
    auto rejected = dynamic_cast<TransferPolicyRepository&>(*stale).setUserRates(b.member(), original.revision, rates, b.actor());
    BOOST_REQUIRE(!rejected);
    BOOST_CHECK(rejected.error().code == ErrorCode::PreconditionFailed);
    BOOST_CHECK(!stale->commit());
    stale.reset();
    auto writer = take(second->beginDriveWrite());
    BOOST_REQUIRE_EQUAL(
        sqlite3_exec(
            b.active,
            "CREATE TEMP TRIGGER reject_audit BEFORE INSERT ON transfer_policy_audit_events BEGIN SELECT RAISE(ABORT,'test'); END",
            nullptr, nullptr, nullptr),
        SQLITE_OK);
    BOOST_CHECK(!dynamic_cast<TransferPolicyRepository&>(*writer).setUserRates(b.member(), change.revision, {}, b.actor()));
    BOOST_CHECK(!writer->commit());
    writer.reset();
    auto reopened = b.connect();
    read = take(reopened->beginDriveRead());
    auto kept = take(dynamic_cast<TransferPolicyReader&>(*read).userRates(b.member()));
    BOOST_CHECK(kept.revision == change.revision);
    BOOST_CHECK(kept.value.upload == rates.upload && kept.value.download == rates.download);
    BOOST_CHECK_EQUAL(b.policyAudit().size(), 1U);
    read.reset();
    auto retention = take(openSqliteAuditRetention(b.fixture.database()));
    take(retention->eraseExpired({ b.actor().observedAt + std::chrono::seconds(1), take(AuditBatchSize::from(10)) }));
    BOOST_CHECK(b.policyAudit().empty());
    read = take(reopened->beginDriveRead());
    BOOST_CHECK(take(dynamic_cast<TransferPolicyReader&>(*read).userRates(b.member())).revision == change.revision);
    read.reset();
}

namespace {
/// 构造多个节点共享同一对象的复制来源。
void addSharedFiles(Backend& b, DirectoryCopyPlan& plan, DriveMetadataStore& store) {
    auto tx = take(store.beginDriveWrite());
    auto blob = bootstrapId<BlobId>(1);
    auto size = take(ByteCount::from(3));
    auto at = b.actor().observedAt;
    BOOST_REQUIRE(tx->blobs().insert({ { blob, take(FileLength::from(3)), take(Sha256::parse(std::string(64, 'a'))),
                                         ContentFormat::Plain, bootstrapId<ContentId>(1) },
                                       BlobState::Available,
                                       at,
                                       at,
                                       {},
                                       {},
                                       {},
                                       size,
                                       {} }));
    BOOST_REQUIRE_EQUAL(sqlite3_exec(b.active, plainBlobOwners, nullptr, nullptr, nullptr), SQLITE_OK);
    BOOST_REQUIRE(tx->storage().reserve(size));
    BOOST_REQUIRE(tx->storage().publishReservation(size));
    for (unsigned n : { 1U, 2U }) {
        auto id = bootstrapId<NodeId>(n);
        take(tx->nodes().insertFile({ { id, b.fixture.accounts.privateSpace, plan.expected.id, std::to_string(n), b.member(), at }, blob }));
        plan.mapping.push_back({ id, bootstrapId<NodeId>(n + 6) });
    }
    QuotaDelta files{ take(ByteCount::from(6)), take(NodeCount::from(2)) };
    BOOST_REQUIRE(tx->quotas().chargeUsed(SpaceQuota{ b.fixture.accounts.privateSpace }, files));
    BOOST_REQUIRE(tx->nodeAccounting().chargeUsed(files.nodes));
    BOOST_REQUIRE(tx->commit());
}

/// 保留每一行的边界和空值，避免拼接后掩盖版本或引用差异。
using Rows = std::vector<std::vector<std::optional<std::string>>>;
/// 在新连接采集副本、引用、账目、目标父版本和审计。
Rows copyState(const Backend& b) {
    auto db = take(openSqliteDatabase(b.fixture.database()));
    Rows rows;
    const auto collect = [](void* data, int count, char** values, char**) {
        auto& row = static_cast<Rows*>(data)->emplace_back();
        for (int i = 0; i < count; ++i) {
            if (values[i])
                row.emplace_back(values[i]);
            else
                row.emplace_back(std::nullopt);
        }
        return 0;
    };
    BOOST_REQUIRE_EQUAL(sqlite3_exec(db->handle(),
                                     "BEGIN;"
                                     "SELECT id,parent_id,blob_id,revision FROM nodes ORDER BY id;"
                                     "SELECT * FROM space_quotas ORDER BY space_id;"
                                     "SELECT * FROM public_contribution_quotas ORDER BY space_id,user_id;"
                                     "SELECT * FROM node_accounting; SELECT * FROM storage_accounting;"
                                     "SELECT * FROM drive_audit_events ORDER BY sequence; COMMIT",
                                     collect, &rows, nullptr),
                        SQLITE_OK);
    return rows;
}
}  // namespace

// 目录包含不可用对象时拒绝复制，先前计量必须回滚。
BOOST_AUTO_TEST_CASE(unavailable_blob_in_directory_rejects_copy_and_rolls_back_charges) {
    Backend b;
    auto plan = b.copyPlan();
    auto store = b.connect();
    addSharedFiles(b, plan, *store);
    auto db = take(openSqliteDatabase(b.fixture.database()));
    BOOST_REQUIRE(db->execute("UPDATE blobs SET state=2,unavailable_reason=0,revision=revision+1 WHERE id='" +
                              bootstrapId<BlobId>(1).toString() + "'"));
    BOOST_REQUIRE_EQUAL(sqlite3_changes(db->handle()), 1);
    auto before = copyState(b);
    auto tx = take(store->beginDriveWrite());
    plan.source = take(tx->tree().activeSubtree(plan.expected.id, {}));
    chargeCopy(*tx, plan, true);
    auto result = dynamic_cast<DirectoryCopyRepository&>(*tx).copyDirectory(plan, b.actor().request);
    BOOST_REQUIRE(!result);
    BOOST_CHECK(result.error().code == ErrorCode::IntegrityError);
    BOOST_CHECK(!tx->commit());
    tx.reset();
    BOOST_CHECK(copyState(b) == before);
    verifyLedger(b);
}

// 跨空间复制复用内容，回执丢失后独立核对完整副本和唯一审计。
BOOST_AUTO_TEST_CASE(copy_shared_files_across_spaces_and_confirm_unknown_commit) {
    Backend b;
    auto plan = b.copyPlan();
    auto store = b.connect();
    addSharedFiles(b, plan, *store);
    auto before = copyState(b);
    auto at = b.actor().observedAt;
    auto blob = bootstrapId<BlobId>(1);
    auto tx = take(store->beginDriveWrite());
    plan.source = take(tx->tree().activeSubtree(plan.expected.id, {}));
    chargeCopy(*tx, plan, true);
    b.failCopyAfterFirstInsert();
    auto failure = dynamic_cast<DirectoryCopyRepository&>(*tx).copyDirectory(plan, b.actor().request);
    BOOST_REQUIRE(!failure);
    BOOST_CHECK(failure.error().code == ErrorCode::StorageFull);
    BOOST_CHECK(b.sawFirstCopyNode);
    BOOST_CHECK(!tx->commit());
    tx.reset();
    BOOST_CHECK(copyState(b) == before);
    verifyLedger(b);
    BOOST_CHECK_EQUAL(b.copyAuditCount(), 0U);
    store = b.connect();
    tx = take(store->beginDriveWrite());
    chargeCopy(*tx, plan, true);
    plan.observedAt -= std::chrono::seconds(1);
    auto copy = take(dynamic_cast<DirectoryCopyRepository&>(*tx).copyDirectory(plan, b.actor().request));
    b.loseNextCommitAcknowledgement();
    auto unknown = tx->commit();
    BOOST_REQUIRE(!unknown);
    BOOST_CHECK(unknown.error().code == ErrorCode::CommitOutcomeUnknown);
    tx.reset();
    store = b.connect();
    auto read = take(store->beginDriveRead());
    auto tree = take(read->tree().activeSubtree(copy.metadata.id, {}));
    BOOST_REQUIRE_EQUAL(tree.members.size(), 4U);
    std::size_t references = 0;
    for (const auto& item : tree.members) {
        BOOST_CHECK(item.node.metadata.spaceId == plan.destinationSpace && item.node.metadata.createdBy == b.member());
        if (item.blobId == blob) ++references;
    }
    BOOST_CHECK_EQUAL(references, 2U);
    BOOST_CHECK_EQUAL(take(read->storage().get()).retained.value(), 3);
    BOOST_CHECK_EQUAL(b.copyAuditCount(), 1U);
    BOOST_CHECK(copy.metadata.createdAt >= at);
    {
        auto db = take(openSqliteDatabase(b.fixture.database()));
        auto audit = take(SqliteStatement::prepare(*db, "SELECT observed_at,first_id,second_id FROM drive_audit_events WHERE kind=8"));
        BOOST_REQUIRE(take(audit->step()));
        BOOST_CHECK(take(readTime(*audit, 0)) == plan.observedAt);
        BOOST_CHECK(take(readId<NodeId>(*audit, 1)) == plan.expected.id);
        BOOST_CHECK(take(readId<NodeId>(*audit, 2)) == copy.metadata.id);
    }
    read.reset();
    tx = take(store->beginDriveWrite());
    plan.destinationParent.revision = take(tx->nodes().find(plan.destinationParent.id))->metadata.revision;
    auto duplicate = dynamic_cast<DirectoryCopyRepository&>(*tx).copyDirectory(plan, b.actor().request);
    BOOST_REQUIRE(!duplicate);
    BOOST_CHECK(duplicate.error().code == ErrorCode::NameConflict);
    tx.reset();
    verifyLedger(b);
}

// 分别验证复制节点数与目标深度的精确边界。
BOOST_AUTO_TEST_CASE(copy_at_node_and_depth_limits) {
    for (bool chain : { false, true }) {
        Backend b;
        auto plan = b.copyPlan();
        auto db = take(openSqliteDatabase(b.fixture.database()));
        const auto count = chain ? 127 : 998;
        const std::string id = "'22222222-2222-4222-8222-'||printf('%012x',i)";
        const auto parent = "'" + plan.expected.id.toString() + "'";
        const auto previous = chain ? "CASE WHEN i=1 THEN " + parent + " ELSE '22222222-2222-4222-8222-'||printf('%012x',i-1) END" : parent;
        BOOST_REQUIRE(db->beginWrite());
        BOOST_REQUIRE(db->execute(
            "WITH RECURSIVE n(i) AS (VALUES(1) UNION ALL SELECT i+1 FROM n WHERE i<" + std::to_string(count) +
            ") INSERT INTO nodes(id,space_id,parent_id,name,kind,created_by,revision,trashed,created_at,updated_at) SELECT " +
            id + ",'" + b.fixture.accounts.privateSpace.toString() + "'," + previous + ",printf('d%d',i),0,'" +
            b.member().toString() + "',1,0,200,200 FROM n"));
        BOOST_REQUIRE(db->execute("UPDATE space_quotas SET used_nodes=used_nodes+" + std::to_string(count) +
                                  " WHERE space_id='" + b.fixture.accounts.privateSpace.toString() +
                                  "'; UPDATE node_accounting SET used_nodes=used_nodes+" + std::to_string(count)));
        BOOST_REQUIRE(db->commit());
        auto store = b.connect();
        auto tx = take(store->beginDriveWrite());
        plan.source = take(tx->tree().activeSubtree(plan.expected.id, {}));
        plan.mapping.clear();
        for (const auto& m : plan.source.members) {
            auto dest = m.node.metadata.id.toString();
            dest[0] = 'e';
            plan.mapping.push_back({ m.node.metadata.id, take(NodeId::parse(dest)) });
        }
        if (!chain) {
            auto charged = tx->quotas().chargeUsed(SpaceQuota{ plan.destinationSpace }, take(validateDirectoryCopyPlan(plan)).total);
            BOOST_REQUIRE(!charged);
            BOOST_CHECK(charged.error().code == ErrorCode::QuotaExceeded);
            BOOST_CHECK(!tx->commit());
            tx = take(store->beginDriveWrite());
        }
        plan.destinationSpace = b.fixture.accounts.privateSpace;
        plan.destinationParent = { bootstrapId<NodeId>(10), {} };
        chargeCopy(*tx, plan, false);
        take(dynamic_cast<DirectoryCopyRepository&>(*tx).copyDirectory(plan, b.actor().request));
        BOOST_REQUIRE(tx->commit());
        verifyLedger(b);
        tx = take(store->beginDriveWrite());
        if (chain) {
            plan.destinationParent = { plan.mapping.front().destination, {} };
            for (auto& entry : plan.mapping) {
                auto fresh = entry.source.toString();
                fresh[0] = 'f';
                entry.destination = take(NodeId::parse(fresh));
            }
        } else {
            take(tx->nodes().insertDirectory({ bootstrapId<NodeId>(0), plan.destinationSpace, plan.expected.id, "extra",
                                               b.member(), b.actor().observedAt }));
            plan.source = take(tx->tree().activeSubtree(plan.expected.id, {}));
            BOOST_REQUIRE_EQUAL(plan.source.members.size(), 1001U);
        }
        auto failed = dynamic_cast<DirectoryCopyRepository&>(*tx).copyDirectory(plan, b.actor().request);
        BOOST_REQUIRE(!failed);
        BOOST_CHECK(failed.error().code == (chain ? ErrorCode::DepthLimitExceeded : ErrorCode::TreeLimitExceeded));
        BOOST_CHECK(!tx->commit());
        verifyLedger(b);
    }
}
}  // namespace anof::testing

namespace anof::testing {
// 引导完成性检查应识别异常的初始策略状态。
BOOST_AUTO_TEST_CASE(bootstrap_requires_initial_policy_state) {
    DeletionFixture owner;
    auto path = owner.root / "bootstrap.sqlite3";
    infrastructure::sqlite::testing::createBootstrappedTestDatabase(path);
    auto db = take(openSqliteDatabase(path));
    using infrastructure::sqlite::detail::verifyInitialized;
    BOOST_REQUIRE(verifyInitialized(*db, bootstrapBudget, true));
    BOOST_REQUIRE(db->execute("INSERT INTO transfer_policy(kind,up,revision) VALUES(1,0,2)"));
    BOOST_CHECK(verifyInitialized(*db, bootstrapBudget));
    auto initial = verifyInitialized(*db, bootstrapBudget, true);
    BOOST_REQUIRE(!initial);
    BOOST_CHECK(initial.error().code == ErrorCode::IntegrityError);
}

// 空间根不能作为复制源，目标不能选在源树内。
BOOST_AUTO_TEST_CASE(copy_rejects_space_root_and_its_own_subtree_as_destination) {
    Backend b;
    auto plan = b.copyPlan();
    auto store = b.connect();
    auto tx = take(store->beginDriveWrite());
    plan.destinationSpace = b.fixture.accounts.privateSpace;
    plan.destinationParent = { bootstrapId<NodeId>(12), {} };
    auto cycle = dynamic_cast<DirectoryCopyRepository&>(*tx).copyDirectory(plan, b.actor().request);
    BOOST_REQUIRE(!cycle);
    BOOST_CHECK(cycle.error().code == ErrorCode::DirectoryCycle);
    BOOST_CHECK(!tx->commit());
    tx = take(store->beginDriveWrite());
    plan.expected = { bootstrapId<NodeId>(10), {} };
    plan.source = take(tx->tree().activeSubtree(plan.expected.id, {}));
    auto root = dynamic_cast<DirectoryCopyRepository&>(*tx).copyDirectory(plan, b.actor().request);
    BOOST_REQUIRE(!root);
    BOOST_CHECK(root.error().code == ErrorCode::Forbidden);
    BOOST_CHECK(!tx->commit());
    BOOST_CHECK_EQUAL(b.copyAuditCount(), 0U);
}
}  // namespace anof::testing

namespace anof::testing {
// 离线上限按在册账户核对，审计失败不能改变设置。
BOOST_AUTO_TEST_CASE(local_user_limit_tracks_registration_and_rolls_back_with_audit) {
    Backend b;
    auto db = take(openSqliteDatabase(b.fixture.database()));
    std::atomic<bool> cancelled{ false };
    MaintenanceContext call{ bootstrapId<OperationId>(12), cancelled };
    auto run = [&](std::optional<UserLimit> limit) {
        return infrastructure::sqlite::detail::userLimitTransaction(*db, bootstrapBudget, call, limit);
    };
    auto initial = run({});
    BOOST_REQUIRE(initial);
    BOOST_CHECK_EQUAL(initial.value().current.occupied.value(), 2);
    auto low = run(take(UserLimit::from(1)));
    BOOST_REQUIRE(!low);
    BOOST_CHECK(low.error().code == MaintenanceError::UserLimitBelowOccupancy);
    const auto two = take(UserLimit::from(2));
    auto changed = run(two);
    BOOST_REQUIRE(changed && changed.value().changed);
    auto same = run(two);
    BOOST_REQUIRE(same && !same.value().changed);
    BOOST_REQUIRE(db->execute(
        "CREATE TEMP TRIGGER reject_limit BEFORE INSERT ON user_limit_audit_events BEGIN SELECT RAISE(ABORT,'test'); END"));
    BOOST_CHECK(!run(take(UserLimit::from(99))));
    db = take(openSqliteDatabase(b.fixture.database()));
    auto reopened = run({});
    BOOST_REQUIRE(reopened);
    BOOST_CHECK(reopened.value().current.limit == two);
    auto audit = take(SqliteStatement::prepare(*db, "SELECT actor,operation_id,old_limit,new_limit FROM user_limit_audit_events"));
    BOOST_REQUIRE(take(audit->step()));
    BOOST_CHECK_EQUAL(take(audit->text(0)), "local_operator");
    BOOST_CHECK(take(readId<OperationId>(*audit, 1)) == call.operationId);
    BOOST_CHECK_EQUAL(take(audit->integer(2)), initial.value().current.limit.value());
    BOOST_CHECK_EQUAL(take(audit->integer(3)), 2);
    BOOST_CHECK(!take(audit->step()));
    cancelled = true;
    BOOST_CHECK(!run(two));
}
}  // namespace anof::testing

namespace anof::testing {
// 离线上限操作必须持有对应实例的真实租约。
BOOST_AUTO_TEST_CASE(offline_limit_requires_matching_instance_and_owned_lease) {
    Backend b;
    const std::atomic<bool> cancelled{ false };
    MaintenanceContext call{ bootstrapId<OperationId>(13), cancelled };
    auto protection = anof::infrastructure::sqlite::testing::plainProtection(b.fixture.root);
    auto access = take(infrastructure::system::makeLinuxOfflineInstanceAccess(*protection));
    auto lease = access->acquireExisting(call, b.fixture.root);
    BOOST_REQUIRE(lease);
    auto writer = take(makeSqliteOfflineUserLimit({ bootstrapBudget, {} }));
    auto result = writer->set(call, *lease.value(), take(UserLimit::from(21)));
    BOOST_REQUIRE(result && result.value().changed);
    auto current = writer->read(call, *lease.value());
    BOOST_REQUIRE(current);
    BOOST_CHECK_EQUAL(current.value().limit.value(), 21);
}
}  // namespace anof::testing
