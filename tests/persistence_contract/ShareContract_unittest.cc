// 用真实凭据检查分享的事务、目录边界、所有者状态和失效处理。
#define BOOST_TEST_MODULE AnofShareContract
#include <anof/application/ports/DirectoryCopyRepository.h>
#include <anof/application/ports/DriveMetadataStore.h>
#include <anof/application/sharing/ShareSaveBudget.h>
#include <tests/persistence_contract/TestShareBackend.h>
#include <tests/support/SharingFixture.h>

#include <boost/test/unit_test.hpp>
using namespace anof;
using namespace anof::testing;

// 未提交的创建不可见。禁用仅暂停访问，撤销后即使恢复启用也不能重新访问。
BOOST_AUTO_TEST_CASE(share_scope_and_lifecycle) {
    auto backend = makeTestShareBackend();
    SharingClock clock;
    auto row = clock.sample();
    auto root = backend->reset(row.owner, row.node, clock.now()).value();
    auto store = backend->connect().value();
    auto issued = backend->protection().issue().value();
    row.id = issued.id;
    ShareCredentials credentials{ issued.digest, std::move(issued.sealed), {} };
    SharingSettings settings;
    settings.maxActiveSharesPerUser = UserShareLimit{};
    settings.maxActiveSharesTotal = InstanceShareLimit{};
    for (bool commit : { false, true }) {
        auto tx = store->beginWrite().value();
        auto& repo = dynamic_cast<ShareRepository&>(*tx);
        BOOST_CHECK(!repo.findShareByKey(row.owner, row.clientShareId).value());
        BOOST_REQUIRE(repo.createShare(row, credentials, settings, sharingId<RequestId>('5')));
        BOOST_CHECK(repo.shareCounts(row.owner, clock.now()).value().full(settings));
        if (commit) BOOST_REQUIRE(tx->commit());
    }
    auto check = [&](bool allowed, bool active) {
        auto read = store->beginRead().value();
        auto& view = dynamic_cast<ShareReader&>(*read);
        BOOST_CHECK(view.shareCounts(row.owner, clock.now()).value().full(settings) == active);
        auto node = view.resolve(row.id, row.node, clock.now());
        BOOST_CHECK(node.hasValue() == allowed);
        if (!node) BOOST_CHECK(node.error().code == ErrorCode::NotFound);
        auto outside = view.resolve(row.id, root, clock.now());
        BOOST_REQUIRE(!outside);
        BOOST_CHECK(outside.error().code == ErrorCode::NotFound);
    };
    check(true, true);
    {
        // 保存不能用另一个连接的授权结果写入。即使事务能看到空间根，分享也只覆盖子目录。
        auto tx = dynamic_cast<DriveMetadataStore&>(*store).beginDriveWrite().value();
        auto& view = dynamic_cast<ShareReader&>(*tx);
        BOOST_REQUIRE(dynamic_cast<DirectoryCopyRepository*>(tx.get()));
        BOOST_REQUIRE(tx->users().find(row.owner).value());
        BOOST_REQUIRE(tx->spaces().findPrivate(row.owner).value());
        BOOST_REQUIRE(view.resolve(row.id, row.node, clock.now()));
        BOOST_CHECK(view.resolve(row.id, root, clock.now()).error().code == ErrorCode::NotFound);
        ShareSaveBudget budget;
        BOOST_REQUIRE(budget.charge(999));
        BOOST_CHECK_EQUAL(budget.read(tx->tree(), row.node).value().members.size(), 1U);
        BOOST_CHECK(budget.read(tx->tree(), root).error().code == ErrorCode::TreeLimitExceeded);
    }
    BOOST_REQUIRE(backend->setOwnerEnabled(false));
    check(false, true);
    BOOST_REQUIRE(backend->setOwnerEnabled(true));
    check(true, true);
    {
        auto tx = store->beginWrite().value();
        auto& repo = dynamic_cast<ShareRepository&>(*tx);
        BOOST_REQUIRE(repo.revokeShare(row.owner, row.id, sharingId<RequestId>('6'), clock.now()).value());
        BOOST_REQUIRE(tx->commit());
    }
    check(false, false);
    {
        auto tx = store->beginWrite().value();
        auto& repo = dynamic_cast<ShareRepository&>(*tx);
        BOOST_REQUIRE(repo.credentials(row.id).value());
        BOOST_REQUIRE(repo.deleteShare(row.owner, row.id, sharingId<RequestId>('7'), clock.now()));
        BOOST_REQUIRE(tx->commit());
    }
    auto read = store->beginRead().value();
    auto& view = dynamic_cast<ShareReader&>(*read);
    BOOST_CHECK(!view.findShare(row.id).value());
    BOOST_CHECK(!view.credentials(row.id).value());
}
