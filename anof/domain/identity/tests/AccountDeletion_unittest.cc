// 验证注销任务从中断处恢复时保留阶段和既有证据。

#define BOOST_TEST_MODULE AnofAccountDeletionValues
#include <anof/domain/identity/AccountDeletion.h>

#include <boost/test/unit_test.hpp>
#include <limits>

using namespace anof;

// 阻塞任务必须从原阶段恢复，进度证据不能倒退。
BOOST_AUTO_TEST_CASE(task_progress_preserves_phase_on_resume_and_monotonic_evidence) {
    const auto user = UserId::parse("00000000-0000-4000-8000-000000000001").value();
    const auto request = RequestId::parse(user.toString()).value();
    const UtcTime now{ std::chrono::seconds(8) };
    AccountDeletionTask task{ { user, ProcessingDeletion{ DeletionPhase::Transfers }, now, now }, user, request, {} };
    BOOST_CHECK(!advanceDeletion(task, CompletedDeletion{}, now));
    auto blocked = advanceDeletion(task, BlockedDeletion{ DeletionPhase::Transfers, DeletionBlockReason::IntegrityError }, UtcTime{});
    BOOST_REQUIRE(blocked);
    BOOST_CHECK(blocked.value().status.updatedAt == now);
    BOOST_CHECK_EQUAL(blocked.value().revision.value(), 2);
    BOOST_CHECK(!advanceDeletion(blocked.value(), ProcessingDeletion{ DeletionPhase::PrivateTree }, now));
    for (auto phase : { DeletionPhase::Transfers, DeletionPhase::PrivateTree, DeletionPhase::PrivateTree, DeletionPhase::Finalize }) {
        blocked = advanceDeletion(blocked.value(), ProcessingDeletion{ phase }, now);
        BOOST_REQUIRE(blocked);
    }
    auto done = advanceDeletion(blocked.value(), CompletedDeletion{}, now);
    BOOST_REQUIRE(done);
    BOOST_CHECK(!advanceDeletion(done.value(), CompletedDeletion{}, now));

    task.revision = Revision::from(std::numeric_limits<std::int64_t>::max()).value();
    auto overflow = advanceDeletion(task, ProcessingDeletion{ DeletionPhase::PrivateTree }, now);
    BOOST_REQUIRE(!overflow);
    BOOST_CHECK(overflow.error().code == ErrorCode::IntegrityError);
}
