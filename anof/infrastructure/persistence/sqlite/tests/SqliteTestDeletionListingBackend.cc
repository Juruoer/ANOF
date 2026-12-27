#include <anof/application/ports/TransferPolicyRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteAccountDeletionRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteStatement.h>
#include <anof/infrastructure/persistence/sqlite/tests/DeletionFixture.h>
#include <tests/persistence_contract/TestDeletionListingBackend.h>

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

/// 在当前事务内建立独立成员和所属空间。
UserProfile addMember(AccountDeletionTransaction& tx, unsigned n, const char* login, UtcTime at) {
    auto seed = bootstrapSeed();
    UserProfile member{ bootstrapId<UserId>(n), take(LoginName::parse(login)), take(DisplayName::parse("Member")), UserRole::Member, true, {}, {}, at, at };
    const auto space = bootstrapId<SpaceId>(n);
    const auto root = bootstrapId<NodeId>(n);
    const QuotaSnapshot quota{ { seed.quotas.privateSpace, { {}, take(NodeCount::from(1)) }, {} }, {} };
    BOOST_REQUIRE(tx.users().insert({ member, std::move(seed.encodedPassword), {} }));
    BOOST_REQUIRE(tx.spaces().insert({ space, SpaceKind::Private, member.id, root }));
    BOOST_REQUIRE(tx.nodes().insertRoot({ root, space, member.id, at }));
    BOOST_REQUIRE(tx.quotas().insert(SpaceQuota{ space }, quota));
    BOOST_REQUIRE(tx.quotas().insert(PublicContributionQuota{ seed.publicSpaceId, member.id }, { { seed.quotas.contribution, {}, {} }, {} }));
    BOOST_REQUIRE(tx.nodeAccounting().chargeUsed(take(NodeCount::from(1))));
    return member;
}

/// 准备不同阶段的任务，使列表续页能够跨越分组边界。
DeletionListingFixture seedListing(const DeletionFixture& fixture) {
    auto store = take(openSqliteDeletionListingStore(fixture.database(), { bootstrapBudget, {} }));
    auto tx = take(store->beginDeletionWrite());
    const auto& accounts = fixture.accounts;
    const auto later = accounts.now + std::chrono::seconds(1);
    auto processing = addMember(*tx, 11, "processing", accounts.now);
    auto blocked = addMember(*tx, 12, "blocked", accounts.now);
    auto& repo = tx->deletions();
    auto accept = [&](const UserProfile& user, UtcTime now) {
        return take(repo.accept({ user.id, user.revision, accounts.administrator, bootstrapId<RequestId>(1), now }));
    };
    auto completed = accept(accounts.member, accounts.now);
    const auto oldId = completed.status.userId;
    completed = take(repo.finishTransfers({ oldId, completed.revision }, later));
    completed = take(repo.purgePrivateBatch({ oldId, completed.revision }, later));
    take(repo.finalize({ oldId, completed.revision }, later));
    auto replacement = addMember(*tx, 13, "member", later);
    accept(processing, later);
    auto blockedTask = accept(blocked, later);
    take(repo.block({ blocked.id, blockedTask.revision }, DeletionBlockReason::IntegrityError, later));
    BOOST_REQUIRE(tx->commit());
    return { std::move(store), { accounts.administrator, UserRole::Administrator, {} }, { replacement.id, UserRole::Member, {} }, processing.id, blocked.id, oldId, processing.login, blocked.login };
}
}  // namespace

/// 给共享列表用例提供真实连接与固定任务位置。
DeletionListingFixture makeDeletionListingFixture() {
    // 公共夹具只持有 Store；临时目录的寿命覆盖该测试进程中的所有连接。
    static std::vector<std::unique_ptr<DeletionFixture>> directories;
    directories.push_back(std::make_unique<DeletionFixture>());
    return seedListing(*directories.back());
}

// 复用登录名的新用户从默认策略开始，旧审计仍归原身份。
BOOST_AUTO_TEST_CASE(reused_login_has_fresh_transfer_policy_and_keeps_old_audit_owner) {
    DeletionFixture fixture;
    auto store = take(openSqliteDeletionListingStore(fixture.database(), { bootstrapBudget, {} }));
    const auto& account = fixture.accounts;
    const auto oldId = account.member.id;
    PolicyChangeActor actor{ account.administrator, bootstrapId<RequestId>(1), account.now };
    auto tx = take(store->beginDeletionWrite());
    auto& policies = dynamic_cast<TransferPolicyRepository&>(*tx);
    take(dynamic_cast<DownloadConcurrencyRepository&>(*tx).setDownloadLimit(oldId, {}, take(TransferCount::from(5)), actor));
    take(policies.setUploadLimit(oldId, {}, take(TransferCount::from(16)), actor));
    take(policies.setUserRates(oldId, {}, { TransferRate{}, {} }, actor));
    auto& repo = tx->deletions();
    auto task = take(repo.accept({ oldId, {}, actor.administrator, actor.request, account.now }));
    task = take(repo.finishTransfers({ oldId, task.revision }, account.now));
    task = take(repo.purgePrivateBatch({ oldId, task.revision }, account.now));
    take(repo.finalize({ oldId, task.revision }, account.now));
    auto replacement = addMember(*tx, 13, "member", account.now);
    BOOST_REQUIRE(tx->commit());
    tx.reset();
    auto read = take(store->beginDeletionListingRead());
    auto& reader = dynamic_cast<TransferPolicyReader&>(*read);
    auto limit = take(reader.uploadLimit(replacement.id));
    auto rates = take(reader.userRates(replacement.id));
    auto downloads = take(dynamic_cast<DownloadConcurrencyReader&>(*read).downloadLimit(replacement.id));
    BOOST_CHECK(!downloads.value && downloads.revision == Revision{});
    BOOST_CHECK(!limit.value && limit.revision == Revision{});
    BOOST_CHECK(!rates.value.upload && !rates.value.download && rates.revision == Revision{});
    read.reset();
    auto db = take(openSqliteDatabase(fixture.database()));
    auto query = take(SqliteStatement::prepare(*db,
                                               "SELECT (SELECT count(*) FROM transfer_policy WHERE user_id=?1),"
                                               "(SELECT count(*) FROM transfer_policy_audit_events WHERE user_id=?1)"));
    BOOST_REQUIRE(query->bindText(1, oldId.toString()));
    BOOST_REQUIRE(take(query->step()));
    BOOST_CHECK_EQUAL(take(query->integer(0)), 0);
    BOOST_CHECK_EQUAL(take(query->integer(1)), 3);
}

// 两段游标范围都应使用索引续查，避免额外排序。
BOOST_AUTO_TEST_CASE(listing_seeks_both_cursor_ranges_without_sorting) {
    DeletionFixture fixture;
    auto db = take(openSqliteDatabase(fixture.database()));
    for (bool filtered : { false, true }) {
        for (bool after : { false, true }) {
            auto q = take(SqliteStatement::prepare(
                *db, "EXPLAIN QUERY PLAN " + infrastructure::sqlite::detail::deletionListingSql(filtered, after)));
            std::string plan;
            while (take(q->step())) plan += take(q->text(3)) + "\n";
            BOOST_TEST_CONTEXT(plan) {
                const std::string index = filtered ? "deletion_state_listing" : "deletion_listing";
                BOOST_CHECK(plan.find(index) != std::string::npos);
                BOOST_CHECK(plan.find("TEMP B-TREE") == std::string::npos);
                if (after) {
                    BOOST_CHECK(plan.find("accepted_at=? AND user_id>?") != std::string::npos);
                    BOOST_CHECK(plan.find("accepted_at<?") != std::string::npos);
                }
            }
        }
    }
}

// 阶段更新不得改变已有列表视图，预算限制仍须生效。
BOOST_AUTO_TEST_CASE(listing_keeps_snapshot_across_phase_change_and_enforces_budgets) {
    DeletionFixture fixture;
    auto f = seedListing(fixture);
    DeletionListing query{ f.administrator, DeletionState::Processing, PageSize::from(1).value(), {}, {} };
    auto read = take(f.store->beginDeletionListingRead());
    BOOST_REQUIRE(!f.store->beginDeletionWrite());
    auto before = take(read->listDeletions(query)).items.at(0).status;
    auto writer = take(openSqliteDeletionListingStore(fixture.database(), { bootstrapBudget, {} }));
    auto tx = take(writer->beginDeletionWrite());
    auto task = take(tx->deletions().findTask(f.processing)).value();
    take(tx->deletions().finishTransfers({ f.processing, task.revision }, task.status.updatedAt + std::chrono::seconds(1)));
    BOOST_REQUIRE(tx->commit());
    auto unchanged = take(read->listDeletions(query)).items.at(0).status;
    BOOST_CHECK(std::get<ProcessingDeletion>(unchanged.progress).phase == DeletionPhase::Transfers);
    read.reset();
    read = take(f.store->beginDeletionListingRead());
    auto changed = take(read->listDeletions(query)).items.at(0).status;
    BOOST_CHECK(std::get<ProcessingDeletion>(changed.progress).phase == DeletionPhase::PrivateTree);
    BOOST_CHECK(changed.acceptedAt == before.acceptedAt);
    BOOST_CHECK(changed.updatedAt > before.updatedAt);
    query.state.reset();
    for (bool instructions : { false, true }) {
        read.reset();
        read = take(f.store->beginDeletionListingRead());
        query.budget = {};
        if (instructions)
            query.budget.instructions = 1;
        else
            query.budget.candidates = 1;
        auto limited = read->listDeletions(query);
        BOOST_REQUIRE(!limited);
        BOOST_CHECK(limited.error().code == ErrorCode::QueryLimitExceeded);
    }
}
}  // namespace anof::testing
