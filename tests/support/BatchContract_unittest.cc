// 核对批次输入、停止信号和逐项结果的公共约定。

#include <anof/application/batch/BatchProgress.h>
#define BOOST_TEST_MODULE AnofBatchContract
#include <anof/application/ports/BatchDispatcher.h>
#include <tests/support/BatchDispatcherFixture.h>
#include <tests/support/BatchExecutionFixture.h>

#include <boost/test/unit_test.hpp>

using namespace anof;

// 批量目标保留顺序并在执行前拒绝重复项。
BOOST_AUTO_TEST_CASE(targets_preserve_order_and_reject_duplicates_before_execution) {
    auto first = InviteId::parse("abcdef00-0000-4000-8000-000000000001").value();
    auto same = InviteId::parse("ABCDEF00-0000-4000-8000-000000000001").value();
    auto second = InviteId::parse("00000000-0000-4000-8000-000000000002").value();
    using Targets = BatchItems<InviteTarget>;
    BOOST_CHECK(!Targets::from({}));
    BOOST_CHECK(!Targets::from({ { first }, { same } }));
    BOOST_CHECK(!Targets::from(std::vector<InviteTarget>(101, { first })));
    auto targets = Targets::from({ { first }, { second } });
    BOOST_REQUIRE(targets);
    BOOST_CHECK(targets.value().items()[0].id == first);
    BOOST_CHECK(targets.value().items()[1].id == second);
}

// 校验游标绑定条件和续查位置。
BOOST_AUTO_TEST_CASE(cursor_binding_and_position) {
    const auto instance = InstanceId::parse("00000000-0000-4000-8000-000000000001").value();
    const auto actor = UserId::parse(instance.toString()).value();
    const auto target = UserId::parse("00000000-0000-4000-8000-000000000002").value();
    ListDeletions query{ DeletionState::Blocked, PageSize::from(1).value(), {} };
    BOOST_CHECK(!deletionListAfter(query, instance, actor).value());
    query.after = DeletionListCursor{ instance, actor, query.state, query.size, { UtcTime{}, target } };
    BOOST_REQUIRE(deletionListAfter(query, instance, actor).value()->userId == target);
    BOOST_CHECK(!deletionListAfter(query, instance, target));
    BOOST_CHECK(!deletionListAfter(query, InstanceId::parse(target.toString()).value(), actor));
    query.after->size = PageSize::from(2).value();
    BOOST_CHECK(!deletionListAfter(query, instance, actor));
    query.after->size = query.size;
    query.state.reset();
    BOOST_CHECK(!deletionListAfter(query, instance, actor));
}

// 检查不同目标的上限以及共享停止信号。
BOOST_AUTO_TEST_CASE(maximum_distinct_targets_and_shared_stop_signal) {
    std::vector<InviteTarget> targets;
    for (std::size_t i = 0; i < kBatchItemLimit; ++i) {
        auto id = InviteId::parse("00000000-0000-4000-8000-000000000" + std::to_string(100 + i));
        BOOST_REQUIRE(id);
        targets.push_back({ id.value() });
    }
    auto batch = BatchItems<InviteTarget>::from(targets);
    BOOST_REQUIRE(batch);
    targets.push_back({ InviteId::parse("00000000-0000-4000-8000-000000000200").value() });
    BOOST_CHECK(!BatchItems<InviteTarget>::from(std::move(targets)));

    RevokeInvitesBatch command{ std::move(batch).value(), {} };
    auto observer = command.stop;
    testing::BatchExecutionFixture fixture;
    fixture.commits.emplace_back([&]() -> Result<void> {
        observer.requestStop();
        fixture.now += kBatchExecutionBudget;
        return ErrorCode::CommitOutcomeUnknown;
    });
    BOOST_CHECK(!command.stop.requested());
    auto result = fixture.commitNext();
    BOOST_REQUIRE(!result);
    BOOST_CHECK(result.error().code == ErrorCode::CommitOutcomeUnknown);
    BOOST_CHECK(command.stop.requested());
    BOOST_CHECK_EQUAL(fixture.started, 1U);
}

// 预算耗尽或提交结果不明时保留已有结果。
BOOST_AUTO_TEST_CASE(batch_budget_and_uncertain_commit_preserve_prior_outcomes) {
    auto makeId = [](int n) { return InviteId::parse("00000000-0000-4000-8000-00000000000" + std::to_string(n)).value(); };
    const auto targets = BatchItems<InviteTarget>::from({ { makeId(1) }, { makeId(2) }, { makeId(3) } }).value();
    for (bool expire : { false, true }) {
        BatchProgress<InviteId> progress(3);
        BatchStopSignal signal;
        testing::BatchExecutionFixture fixture;
        fixture.commits.emplace_back([&]() -> Result<void> {
            if (expire) fixture.now += kBatchExecutionBudget;
            return {};
        });
        fixture.commits.emplace_back([]() -> Result<void> { return ErrorCode::CommitOutcomeUnknown; });
        while (progress.begin(targets, signal, fixture.now)) {
            auto write = fixture.commitNext();
            progress.record(targets, write ? Result<std::monostate>{ std::monostate{} } : Result<std::monostate>{ write.error() });
        }
        auto results = progress.take();
        BOOST_REQUIRE_EQUAL(results.size(), 3U);
        BOOST_CHECK(std::holds_alternative<std::monostate>(results[0].outcome));
        BOOST_CHECK_EQUAL(fixture.started, expire ? 1U : 2U);
        if (!expire) BOOST_CHECK(std::holds_alternative<BatchCommitUnknown>(results[1].outcome));
        BOOST_CHECK(std::get<BatchUnexecuted>(results[2].outcome).reason ==
                    (expire ? BatchStop::BudgetExceeded : BatchStop::CommitUnknown));
    }
}

// 传输夹具同时暴露两种必需的调度端口。
BOOST_AUTO_TEST_CASE(transport_fixture_exposes_both_required_dispatchers) {
    testing::BatchDispatcherFixture fixture;
    fixture.list = [](RequestContext, ListDeletions, Completion<BoundDeletionPage>) -> TaskSubmission {
        return SubmitError::QueueFull;
    };
    fixture.purge = [](RequestContext, PurgeTrashBatch, Completion<BatchReply<TrashId>>) -> TaskSubmission {
        return SubmitError::Stopping;
    };
    auto id = TrashId::parse("00000000-0000-4000-8000-000000000001").value();
    RequestContext context{ { SessionDigest({}), CredentialMode::Bearer }, RequestId::parse(id.toString()).value() };
    ManagementBatchDispatcher& accounts = fixture;
    DriveBatchDispatcher& files = fixture;
    BOOST_CHECK(std::get<SubmitError>(accounts.submit(context, ListDeletions{}, {})) == SubmitError::QueueFull);
    auto targets = TrashTargets::from({ { id, TrashCondition{ id, {} } } }).value();
    BOOST_CHECK(std::get<SubmitError>(files.submit(context, PurgeTrashBatch{ std::move(targets), {} }, {})) == SubmitError::Stopping);
}
