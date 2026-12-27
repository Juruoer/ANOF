// 验证注销列表分页、过滤和续读条件。

#define BOOST_TEST_MODULE AnofDeletionListingContract
#include <tests/persistence_contract/TestDeletionListingBackend.h>

#include <boost/test/unit_test.hpp>

using namespace anof;
using namespace anof::testing;

// 受理时间相同或登录名已复用时仍能区分任务。
BOOST_AUTO_TEST_CASE(tied_acceptance_and_completed_login_reuse) {
    auto f = makeDeletionListingFixture();
    auto read = f.store->beginDeletionListingRead();
    BOOST_REQUIRE(read);
    DeletionListing query{ f.administrator, {}, PageSize::from(1).value(), {}, {} };
    for (auto id : { f.processing, f.blocked, f.completed }) {
        auto page = read.value()->listDeletions(query);
        BOOST_REQUIRE(page);
        BOOST_REQUIRE_EQUAL(page.value().items.size(), 1U);
        const auto& item = page.value().items.front();
        BOOST_CHECK(item.status.userId == id);
        if (id == f.completed) {
            BOOST_CHECK(std::holds_alternative<CompletedDeletion>(item.status.progress));
            BOOST_CHECK(!item.loginName);
            BOOST_CHECK(!page.value().next);
        } else {
            BOOST_REQUIRE(item.loginName);
            BOOST_CHECK(*item.loginName == (id == f.blocked ? f.blockedLogin : f.processingLogin));
            BOOST_REQUIRE(page.value().next);
            BOOST_CHECK(page.value().next->userId == id);
            BOOST_CHECK(page.value().next->acceptedAt == item.status.acceptedAt);
            if (query.after) BOOST_CHECK(query.after->acceptedAt == item.status.acceptedAt);
        }
        query.after = page.value().next;
    }
}

// 检查状态过滤和管理员权限。
BOOST_AUTO_TEST_CASE(state_filter_and_admin_authorization) {
    auto f = makeDeletionListingFixture();
    auto read = f.store->beginDeletionListingRead();
    BOOST_REQUIRE(read);
    DeletionListing query{ f.administrator, DeletionState::Blocked, PageSize::from(2).value(), {}, {} };
    auto page = read.value()->listDeletions(query);
    BOOST_REQUIRE(page);
    BOOST_REQUIRE_EQUAL(page.value().items.size(), 1U);
    BOOST_CHECK(!page.value().next);
    const auto& task = page.value().items.front().status;
    BOOST_CHECK(task.userId == f.blocked);
    auto blocked = std::get_if<BlockedDeletion>(&task.progress);
    BOOST_REQUIRE(blocked);
    BOOST_CHECK(blocked->reason == DeletionBlockReason::IntegrityError);
    query.actor = f.ordinaryMember;
    auto denied = read.value()->listDeletions(query);
    BOOST_REQUIRE(!denied);
    BOOST_CHECK(denied.error().code == ErrorCode::Forbidden);
}
