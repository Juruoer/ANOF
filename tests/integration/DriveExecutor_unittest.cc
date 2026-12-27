// 验证文件树单项与批量请求在共享队列中的执行和收尾。

#define BOOST_TEST_MODULE DriveExecutorIntegration
#include <anof/runtime/BrowseExecutor.h>
#include <anof/runtime/DriveExecutor.h>
#include <muduox/net/EventLoop.h>
#include <tests/integration/DriveFixture.h>
#include <tests/support/EventLoopWait.h>

#include <atomic>
#include <future>
using namespace anof;
using namespace anof::runtime;
using namespace anof::testing::drive;
namespace {
struct Runtime : Fixture {
    muduox::net::EventLoop loop;
    MetadataExecutor metadata{ loop, { 4, 4 } };
    DriveExecutor drive;
    explicit Runtime(DriveExecutor::BatchNow now = std::chrono::steady_clock::now) : drive(loop, metadata, 2, std::move(now)) {}
    BrowseExecutor browse{ loop, metadata };
    void start(bool brokenIds = false, std::function<void()> beforeTrashId = {}) {
        resources = {};
        bool ready = false;
        BOOST_REQUIRE(metadata.start([this, brokenIds, beforeTrashId]() -> Result<MetadataWorkerResources> {
            auto r = makeInstanceMetadataResources(root / ".anof/metadata.sqlite3");
            if (!r) return r.error();
            if (brokenIds) {
                struct ThrowingIds : DriveIdGenerator { Result<TrashId> trashId() override { throw std::runtime_error("injected id failure"); } };
                r.value().driveIds = std::make_unique<ThrowingIds>();
            }
            if (beforeTrashId) {
                struct HookedIds final : DriveIdGenerator {
                    std::unique_ptr<DriveIdGenerator> inner;
                    std::function<void()> hook;
                    HookedIds(std::unique_ptr<DriveIdGenerator> ids, std::function<void()> callback)
                        : inner(std::move(ids)), hook(std::move(callback)) {}
                    Result<TrashId> trashId() override { hook(); return inner->trashId(); }
                };
                r.value().driveIds = std::make_unique<HookedIds>(std::move(r.value().driveIds), beforeTrashId);
            }
            return std::move(r).value(); }, [&](auto r) {BOOST_REQUIRE(r); ready = true; }));
        BOOST_REQUIRE(anof::test::waitFor(loop, [&] { return ready; }));
    }
    ~Runtime() {
        browse.requestStop();
        drive.requestStop();
        metadata.requestStop();
        if (!anof::test::waitFor(loop, [&] { return metadata.snapshot().state == MetadataExecutorState::Stopped && drive.stopped(); })) std::terminate();
    }
    template <class T, class C>
    Result<T> run(C c) { return run<T>(drive, std::move(c)); }
    template <class T, class D, class C>
    Result<T> run(D& dispatcher, C c) {
        std::optional<Result<T>> result;
        auto task = dispatcher.submit(*admin, std::move(c), [&](TaskCompletion<T> completed) {
            BOOST_REQUIRE(std::holds_alternative<Result<T>>(completed.outcome));
            result.emplace(std::move(std::get<Result<T>>(completed.outcome)));
        });
        BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(task));
        BOOST_CHECK(!result);
        BOOST_REQUIRE(anof::test::waitFor(loop, [&] { return result.has_value(); }));
        return std::move(*result);
    }
};

/// 控制元数据线程的进度，为任务排队与停止建立确定的先后关系。
struct Gate {
    std::promise<void> release;
    std::shared_future<void> future = release.get_future().share();
    std::atomic<bool> entered{ false };
    bool released = false;
    void open() {
        if (!released) {
            released = true;
            release.set_value();
        }
    }
    ~Gate() { open(); }
};
struct ReleaseGate {
    Gate& gate;
    ~ReleaseGate() { gate.open(); }
};
}  // namespace

// 各类文件管理命令共用工作线程，停机时排空已接纳项。
BOOST_AUTO_TEST_CASE(all_commands_share_worker_and_shutdown_drains) {
    Runtime f;
    auto upload = f.publish(f.createUpload(f.personal->rootNodeId, "source"));
    auto file = f.node(*upload.resultNodeId);
    f.start();
    auto moved = take(f.run<NodeDetails>(UpdateNodeCommand{ file.metadata.id, NodeCondition{ file.metadata.id, file.metadata.revision }, {}, "renamed" }));
    auto copy = take(f.run<NodeDetails>(CopyNodeCommand{ moved.metadata.id, NodeCondition{ moved.metadata.id, moved.metadata.revision }, f.personal->id, f.personal->rootNodeId, "copy" }));
    auto search = take(f.run<BrowseNodePage>(f.browse, BrowseSearchCommand{ { kNodeOrder, {}, {} }, f.personal->id, SearchText::parse("copy").value() }));
    BOOST_REQUIRE_EQUAL(search.items.size(), 1);
    auto trash = take(f.run<TrashView>(TrashNodeCommand{ copy.metadata.id, NodeCondition{ copy.metadata.id, copy.metadata.revision } }));
    take(f.run<HistoricalTrashView>(f.browse, GetHistoricalTrashCommand{ trash.entry.id }));
    auto list = take(f.run<BrowseTrashPage>(f.browse, BrowseTrashCommand{ { kTrashOrder, {}, {} }, f.personal->id, {} }));
    BOOST_REQUIRE_EQUAL(list.items.size(), 1);
    auto restored = take(f.run<NodeDetails>(f.browse, RestoreOriginalPathCommand{ trash.entry.id, TrashCondition{ trash.entry.id, trash.entry.revision } }));
    trash = take(f.run<TrashView>(TrashNodeCommand{ restored.metadata.id, NodeCondition{ restored.metadata.id, restored.metadata.revision } }));
    BOOST_REQUIRE(f.run<void>(PurgeTrashCommand{ trash.entry.id, TrashCondition{ trash.entry.id, trash.entry.revision } }));
    BOOST_CHECK_EQUAL(f.drive.outstanding(), 0);
}

// 取消和异常回调都要按原有容量规则释放请求。
BOOST_AUTO_TEST_CASE(capacity_cancel_and_callback_exception_keep_retirement_bounded) {
    Gate gate;
    Runtime f;
    ReleaseGate release{ gate };
    f.start();
    auto blocker = f.metadata.submitOperation([&](auto&) -> Result<void> {gate.entered = true; gate.future.wait(); return {}; }, [](auto) {});
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(blocker));
    BOOST_REQUIRE(anof::test::waitFor(f.loop, [&] { return gate.entered.load(); }));
    PurgeTrashCommand command{ TrashId::parse("10000000-0000-4000-8000-000000000001").value(), TrashCondition{ TrashId::parse("10000000-0000-4000-8000-000000000001").value(), {} } };
    unsigned delivered = 0;
    auto first = f.drive.submit(*f.admin, command, [&](TaskCompletion<void> c) {
        BOOST_CHECK(std::holds_alternative<CancelledBeforeStart>(c.outcome));
        ++delivered;
    });
    auto second = f.drive.submit(*f.admin, command, [&](TaskCompletion<void> c) {
        BOOST_REQUIRE(std::holds_alternative<CancelledBeforeStart>(c.outcome));
        ++delivered;
        throw std::runtime_error("injected callback failure");
    });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(first));
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(second));
    auto rejected = f.drive.submit(*f.admin, command, [&](auto) { BOOST_FAIL("rejected task callback"); });
    BOOST_REQUIRE(std::holds_alternative<SubmitError>(rejected));
    BOOST_CHECK(std::get<SubmitError>(rejected) == SubmitError::QueueFull);
    BOOST_CHECK(std::get<AcceptedTask>(first).handle->cancelBeforeStart() == CancelBeforeStartResult::Cancelled);
    f.drive.requestStop();
    rejected = f.drive.submit(*f.admin, command, [&](auto) { BOOST_FAIL("stopping task callback"); });
    BOOST_CHECK(std::get<SubmitError>(rejected) == SubmitError::Stopping);
    BOOST_CHECK(!f.drive.stopped());
    f.metadata.requestStop();
    gate.open();
    BOOST_REQUIRE(anof::test::waitFor(f.loop, [&] { return f.metadata.snapshot().state == MetadataExecutorState::Stopped; }));
    BOOST_CHECK_EQUAL(delivered, 2);
    BOOST_CHECK(f.drive.stopped());
    BOOST_CHECK_EQUAL(f.metadata.snapshot().callbackExceptions, 1);
}

// 写入抛出异常后返回未知结果且不遗失名额。
BOOST_AUTO_TEST_CASE(write_exception_is_unknown_and_does_not_leak_capacity) {
    Runtime f;
    auto node = f.mkdir(*f.admin, *f.personal, f.personal->rootNodeId, "folder");
    f.start(true);
    auto result = f.run<TrashView>(TrashNodeCommand{ node.metadata.id, NodeCondition{ node.metadata.id, node.metadata.revision } });
    BOOST_REQUIRE(!result);
    BOOST_CHECK(result.error().code == ErrorCode::CommitOutcomeUnknown);
    auto found = take(f.run<BrowseNodePage>(f.browse, BrowseSearchCommand{ { kNodeOrder, {}, {} }, f.personal->id, SearchText::parse("folder").value() }));
    BOOST_CHECK_EQUAL(found.items.size(), 1);
    BOOST_CHECK_EQUAL(f.drive.outstanding(), 0);
}

// 停止时允许已启动的事务完成，取消不能打断它。
BOOST_AUTO_TEST_CASE(running_write_rejects_cancellation_and_finishes_during_stop) {
    Gate gate;
    Runtime f;
    ReleaseGate release{ gate };
    auto node = f.mkdir(*f.admin, *f.personal, f.personal->rootNodeId, "before");
    f.resources = {};
    struct GatedClock : Clock {
        std::unique_ptr<Clock> inner;
        Gate& gate;
        mutable bool first = true;
        GatedClock(std::unique_ptr<Clock> c, Gate& g) : inner(std::move(c)), gate(g) {}
        UtcTime now() const override {
            if (first) {
                first = false;
                gate.entered = true;
                gate.future.wait();
            }
            return inner->now();
        }
    };
    bool ready = false;
    BOOST_REQUIRE(f.metadata.start([&]() -> Result<MetadataWorkerResources> {
        auto r = makeInstanceMetadataResources(f.root / ".anof/metadata.sqlite3");
        if (!r) return r.error();
        r.value().clock = std::make_unique<GatedClock>(std::move(r.value().clock), gate);
        return std::move(r).value(); }, [&](auto r) {BOOST_REQUIRE(r); ready = true; }));
    BOOST_REQUIRE(anof::test::waitFor(f.loop, [&] { return ready; }));
    unsigned completed = 0;
    auto task = f.drive.submit(*f.admin, UpdateNodeCommand{ node.metadata.id, NodeCondition{ node.metadata.id, node.metadata.revision }, {}, "after" },
                               [&](TaskCompletion<NodeDetails> c) {
                                   BOOST_REQUIRE(std::holds_alternative<Result<NodeDetails>>(c.outcome));
                                   auto result = take(std::move(std::get<Result<NodeDetails>>(c.outcome)));
                                   BOOST_CHECK_EQUAL(result.metadata.name, "after");
                                   ++completed;
                               });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(task));
    BOOST_REQUIRE(anof::test::waitFor(f.loop, [&] { return gate.entered.load(); }));
    BOOST_CHECK(std::get<AcceptedTask>(task).handle->cancelBeforeStart() == CancelBeforeStartResult::AlreadyRunning);
    f.drive.requestStop();
    f.metadata.requestStop();
    BOOST_CHECK(!f.drive.stopped());
    BOOST_CHECK_EQUAL(f.drive.outstanding(), 1);
    gate.open();
    BOOST_REQUIRE(anof::test::waitFor(f.loop, [&] { return f.metadata.snapshot().state == MetadataExecutorState::Stopped; }));
    BOOST_CHECK_EQUAL(completed, 1);
    BOOST_CHECK(f.drive.stopped());
    f.reopen();
    BOOST_CHECK_EQUAL(f.node(node.metadata.id).metadata.name, "after");
}

namespace {
NodeTargets nodes(std::initializer_list<NodeDetails> values) {
    std::vector<ConditionalTarget<NodeId, DriveCondition>> result;
    for (const auto& value : values)
        result.push_back({ value.metadata.id, NodeCondition{ value.metadata.id, value.metadata.revision } });
    return take(NodeTargets::from(std::move(result)));
}
TrashTargets entries(std::initializer_list<TrashEntry> values) {
    std::vector<ConditionalTarget<TrashId, DriveCondition>> result;
    for (const auto& entry : values) result.push_back({ entry.id, TrashCondition{ entry.id, entry.revision } });
    return take(TrashTargets::from(std::move(result)));
}
TrashEntry trash(Fixture& f, NodeId id) {
    auto current = f.node(id);
    return take(f.service().execute(*f.admin, TrashNodeCommand{ id, NodeCondition{ id, current.metadata.revision } })).entry;
}
}  // namespace

// 按输入次序交付移动结果，重名只影响对应目标。
BOOST_AUTO_TEST_CASE(batch_move_preserves_order_and_rejects_conflicts_independently) {
    Runtime f;
    auto root = f.personal->rootNodeId;
    auto other = f.mkdir(*f.admin, *f.personal, root, "source");
    auto dest = f.mkdir(*f.admin, *f.personal, root, "destination");
    auto first = f.mkdir(*f.admin, *f.personal, root, "same");
    auto duplicate = f.mkdir(*f.admin, *f.personal, other.metadata.id, "same");
    auto foreign = f.mkdir(*f.admin, *f.common, f.common->rootNodeId, "public");
    auto last = f.mkdir(*f.admin, *f.personal, root, "last");
    f.start();
    auto result = take(f.run<BatchReply<NodeId>>(MoveNodesBatch{ dest.metadata.id, nodes({ first, duplicate, foreign, last }), {} }));
    BOOST_REQUIRE_EQUAL(result.size(), 4U);
    BOOST_CHECK(std::holds_alternative<std::monostate>(result[0].outcome));
    BOOST_CHECK(std::get<BatchRejected>(result[1].outcome).code == ErrorCode::NameConflict);
    BOOST_CHECK(std::get<BatchRejected>(result[2].outcome).code == ErrorCode::CrossSpaceMove);
    BOOST_CHECK(std::holds_alternative<std::monostate>(result[3].outcome));
    f.reopen();
    BOOST_CHECK(f.node(first.metadata.id).metadata.parentId == dest.metadata.id);
    BOOST_CHECK(f.node(duplicate.metadata.id).metadata.parentId == other.metadata.id);
    BOOST_CHECK(f.node(last.metadata.id).metadata.parentId == dest.metadata.id);
}

// 父子节点按指定顺序移入回收站，每项都要检查强条件。
BOOST_AUTO_TEST_CASE(trash_batch_honors_parent_child_input_order_and_strong_conditions) {
    for (bool parentFirst : { true, false }) {
        Runtime f;
        auto parent = f.mkdir(*f.admin, *f.personal, f.personal->rootNodeId, "parent");
        auto child = f.mkdir(*f.admin, *f.personal, parent.metadata.id, "child");
        parent = f.node(parent.metadata.id);
        auto selected = parentFirst ? nodes({ parent, child }) : nodes({ child, parent });
        f.start();
        auto reply = take(f.run<BatchReply<NodeId, TrashId>>(TrashNodesBatch{ std::move(selected), {} }));
        BOOST_REQUIRE_EQUAL(reply.size(), 2U);
        const auto entry = std::get<TrashId>(reply[0].outcome);
        BOOST_CHECK(reply[0].id == (parentFirst ? parent.metadata.id : child.metadata.id));
        BOOST_CHECK(std::get<BatchRejected>(reply[1].outcome).code ==
                    (parentFirst ? ErrorCode::NotFound : ErrorCode::PreconditionFailed));
        f.reopen();
        auto snapshot = take(f.store().beginDriveRead());
        auto saved = take(snapshot->trash().find(entry));
        BOOST_REQUIRE(saved);
        BOOST_CHECK(saved->rootNodeId == reply[0].id);
        BOOST_CHECK_EQUAL(saved->nodeCount.value(), parentFirst ? 2 : 1);
    }
}

// 批量恢复可补建祖先，额度不足时撤销该项全部写入。
BOOST_AUTO_TEST_CASE(batch_restore_rebuilds_ancestors_or_rolls_back_quota_failure) {
    for (bool constrain : { false, true }) {
        Runtime f;
        auto ancestor = f.mkdir(*f.admin, *f.personal, f.personal->rootNodeId, "a");
        auto child = f.mkdir(*f.admin, *f.personal, ancestor.metadata.id, "b");
        auto nested = f.mkdir(*f.admin, *f.personal, child.metadata.id, "c");
        auto leaf = trash(f, nested.metadata.id);
        auto tree = trash(f, ancestor.metadata.id);
        if (constrain) {
            auto tx = take(f.store().beginDriveWrite());
            auto scope = SpaceQuota{ f.personal->id };
            auto q = take(tx->quotas().get(scope));
            take(tx->quotas().setLimit(scope, q.revision, { q.state.limit.bytes, take(q.state.used.nodes.add(1)) }));
            BOOST_REQUIRE(tx->commit());
        }
        f.start();
        auto reply = take(f.run<BatchReply<TrashId, NodeId>>(RestoreTrashBatch{ entries({ leaf, tree }), {} }));
        BOOST_REQUIRE_EQUAL(reply.size(), 2U);
        if (constrain) {
            BOOST_CHECK(std::get<BatchRejected>(reply[0].outcome).code == ErrorCode::QuotaExceeded);
            BOOST_CHECK(std::get<NodeId>(reply[1].outcome) == ancestor.metadata.id);
        } else {
            BOOST_CHECK(std::get<NodeId>(reply[0].outcome) == nested.metadata.id);
            BOOST_CHECK(std::get<BatchRejected>(reply[1].outcome).code == ErrorCode::NameConflict);
        }
        f.reopen();
        auto read = take(f.store().beginDriveRead());
        BOOST_CHECK(bool(take(read->trash().find(leaf.id))) == constrain);
        BOOST_CHECK(bool(take(read->trash().find(tree.id))) != constrain);
        BOOST_CHECK_EQUAL(take(read->quotas().get(SpaceQuota{ f.personal->id })).state.used.nodes.value(), constrain ? 4 : 6);
    }
}

// 清除按整树扣回用量，下一项开始前检查剩余预算。
BOOST_AUTO_TEST_CASE(batch_purge_charges_whole_tree_and_checks_budget_before_next_target) {
    unsigned turns = 0;
    Runtime f([&] { return std::chrono::steady_clock::time_point{} + (turns++ ? kBatchExecutionBudget : std::chrono::seconds(0)); });
    auto tree = f.mkdir(*f.admin, *f.personal, f.personal->rootNodeId, "tree");
    for (unsigned i = 0; i < 80; ++i) f.mkdir(*f.admin, *f.personal, tree.metadata.id, "child" + std::to_string(i));
    auto first = trash(f, tree.metadata.id);
    auto last = trash(f, f.mkdir(*f.admin, *f.personal, f.personal->rootNodeId, "keep").metadata.id);
    f.start();
    auto result = take(f.run<BatchReply<TrashId>>(PurgeTrashBatch{ entries({ first, last }), {} }));
    BOOST_REQUIRE_EQUAL(result.size(), 2U);
    BOOST_CHECK(std::holds_alternative<std::monostate>(result[0].outcome));
    BOOST_CHECK(std::get<BatchUnexecuted>(result[1].outcome).reason == BatchStop::BudgetExceeded);
    f.reopen();
    auto read = take(f.store().beginDriveRead());
    BOOST_CHECK(!take(read->trash().find(first.id)));
    BOOST_CHECK(take(read->trash().find(last.id)));
    BOOST_CHECK_EQUAL(take(read->quotas().get(SpaceQuota{ f.personal->id })).state.used.nodes.value(), 2);
}

// 批次只占一个名额，停止时完成当前写入并跳过其余目标。
BOOST_AUTO_TEST_CASE(batch_retains_one_slot_drains_running_write_and_skips_remaining_targets) {
    Gate gate;
    Runtime f;
    ReleaseGate release{ gate };
    auto first = f.mkdir(*f.admin, *f.personal, f.personal->rootNodeId, "first");
    auto next = f.mkdir(*f.admin, *f.personal, f.personal->rootNodeId, "next");
    f.start(false, [&] { gate.entered = true; gate.future.wait(); });
    using Reply = BatchReply<NodeId, TrashId>;
    std::optional<TaskCompletion<Reply>> final;
    auto submitted = f.drive.submit(*f.admin, TrashNodesBatch{ nodes({ first, next }), {} }, [&](TaskCompletion<Reply> done) {
        BOOST_CHECK_EQUAL(f.drive.outstanding(), 1U);
        final.emplace(std::move(done));
    });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(submitted));
    auto& handle = std::get<AcceptedTask>(submitted).handle;
    BOOST_REQUIRE(anof::test::waitFor(f.loop, [&] { return gate.entered.load(); }));
    BOOST_CHECK(handle->cancelBeforeStart() == CancelBeforeStartResult::AlreadyRunning);
    f.drive.requestStop();
    f.metadata.requestStop();
    BOOST_CHECK(!f.drive.stopped());
    gate.open();
    BOOST_REQUIRE(anof::test::waitFor(f.loop, [&] { return f.drive.stopped(); }));
    BOOST_REQUIRE(final);
    BOOST_CHECK_EQUAL(handle->id(), final->taskId);
    BOOST_CHECK(handle->cancelBeforeStart() == CancelBeforeStartResult::AlreadyTerminal);
    auto reply = take(std::move(std::get<Result<Reply>>(final->outcome)));
    BOOST_CHECK(std::holds_alternative<TrashId>(reply[0].outcome));
    BOOST_CHECK(std::get<BatchUnexecuted>(reply[1].outcome).reason == BatchStop::ServiceUnavailable);
    f.reopen();
    BOOST_CHECK(f.node(next.metadata.id).metadata.parentId == f.personal->rootNodeId);
}

// 两项之间允许撤销会话生效，下一项不得沿用旧授权。
BOOST_AUTO_TEST_CASE(batch_yields_to_session_revocation_before_next_target) {
    Gate gate;
    Runtime f;
    ReleaseGate release{ gate };
    auto first = f.mkdir(*f.admin, *f.personal, f.personal->rootNodeId, "first");
    auto next = f.mkdir(*f.admin, *f.personal, f.personal->rootNodeId, "next");
    auto last = f.mkdir(*f.admin, *f.personal, f.personal->rootNodeId, "last");
    f.start(false, [&] { gate.entered = true; gate.future.wait(); });
    using Reply = BatchReply<NodeId, TrashId>;
    std::optional<Result<Reply>> final;
    auto submitted = f.drive.submit(*f.admin, TrashNodesBatch{ nodes({ first, next, last }), {} }, [&](TaskCompletion<Reply> done) {
        final.emplace(std::move(std::get<Result<Reply>>(done.outcome)));
    });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(submitted));
    BOOST_REQUIRE(anof::test::waitFor(f.loop, [&] { return gate.entered.load(); }));
    const auto user = *f.personal->ownerId;
    auto revoke = f.metadata.submitOperation([user](MetadataWorkerResources& resources) -> Result<void> {
        auto tx = resources.metadata->beginWrite();
        if (!tx) return tx.error();
        auto revoked = tx.value()->sessions().revokeAll(user, resources.clock->now());
        if (!revoked) return revoked.error();
        return tx.value()->commit(); }, [](auto done) { BOOST_CHECK(std::get<Result<void>>(done.outcome)); });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(revoke));
    gate.open();
    BOOST_REQUIRE(anof::test::waitFor(f.loop, [&] { return final.has_value(); }));
    auto reply = take(std::move(*final));
    BOOST_REQUIRE_EQUAL(reply.size(), 3U);
    BOOST_CHECK(std::holds_alternative<TrashId>(reply[0].outcome));
    BOOST_CHECK(std::get<BatchRejected>(reply[1].outcome).code == ErrorCode::Unauthenticated);
    BOOST_CHECK(std::get<BatchUnexecuted>(reply[2].outcome).reason == BatchStop::AuthorizationChanged);
    f.reopen();
    BOOST_CHECK(f.node(next.metadata.id).metadata.parentId == f.personal->rootNodeId);
    BOOST_CHECK(f.node(last.metadata.id).metadata.parentId == f.personal->rootNodeId);
}

// 保留已成功项，只报告一次提交未知的目标。
BOOST_AUTO_TEST_CASE(batch_preserves_previous_success_and_reports_uncertain_target_once) {
    Runtime f;
    auto first = f.mkdir(*f.admin, *f.personal, f.personal->rootNodeId, "first");
    auto next = f.mkdir(*f.admin, *f.personal, f.personal->rootNodeId, "next");
    auto last = f.mkdir(*f.admin, *f.personal, f.personal->rootNodeId, "last");
    unsigned writes = 0;
    f.start(false, [&] { if (++writes == 2) throw std::runtime_error("injected uncertain write"); });
    auto reply = take(f.run<BatchReply<NodeId, TrashId>>(TrashNodesBatch{ nodes({ first, next, last }), {} }));
    BOOST_CHECK_EQUAL(writes, 2U);
    BOOST_CHECK(std::holds_alternative<TrashId>(reply[0].outcome));
    BOOST_CHECK(std::holds_alternative<BatchCommitUnknown>(reply[1].outcome));
    BOOST_CHECK(std::get<BatchUnexecuted>(reply[2].outcome).reason == BatchStop::CommitUnknown);
    BOOST_REQUIRE(f.run<HistoricalTrashView>(f.browse, GetHistoricalTrashCommand{ std::get<TrashId>(reply[0].outcome) }));
}

// 会话无效应在首笔写入前拒绝，单项目标不可见不影响其余项。
BOOST_AUTO_TEST_CASE(batch_session_rejection_precedes_any_write_and_hidden_target_is_local) {
    Runtime f;
    const auto owner = *f.admin;
    auto privateNode = f.mkdir(owner, *f.personal, f.personal->rootNodeId, "private");
    auto member = f.member("batch_member");
    auto publicNode = f.mkdir(member, *f.common, f.common->rootNodeId, "public");
    auto selected = nodes({ privateNode, publicNode });
    f.start();
    f.admin = member;
    f.admin->credential.mode = CredentialMode::Cookie;
    auto denied = f.run<BatchReply<NodeId, TrashId>>(TrashNodesBatch{ selected, {} });
    BOOST_REQUIRE(!denied);
    BOOST_CHECK(denied.error().code == ErrorCode::Unauthenticated);
    f.admin = member;
    auto results = take(f.run<BatchReply<NodeId, TrashId>>(TrashNodesBatch{ selected, {} }));
    BOOST_CHECK(std::get<BatchRejected>(results[0].outcome).code == ErrorCode::NotFound);
    BOOST_CHECK(std::holds_alternative<TrashId>(results[1].outcome));
    f.reopen();
    BOOST_CHECK(f.node(privateNode.metadata.id).metadata.parentId == f.personal->rootNodeId);
}

// 排队批次允许取消，但回调退出前继续占用共享名额。
BOOST_AUTO_TEST_CASE(queued_batch_can_cancel_and_shares_command_capacity_until_callback_returns) {
    Gate gate;
    Runtime f;
    ReleaseGate release{ gate };
    auto node = f.mkdir(*f.admin, *f.personal, f.personal->rootNodeId, "keep");
    auto selected = nodes({ node });
    f.start();
    auto blocker = f.metadata.submitOperation([&](auto&) -> Result<void> {
        gate.entered = true;
        gate.future.wait();
        return {}; }, [](auto) {});
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(blocker));
    BOOST_REQUIRE(anof::test::waitFor(f.loop, [&] { return gate.entered.load(); }));
    unsigned callbacks = 0;
    using Reply = BatchReply<NodeId, TrashId>;
    auto cancelled = f.drive.submit(*f.admin, TrashNodesBatch{ selected, {} }, [&](TaskCompletion<Reply> done) {
        BOOST_CHECK(std::holds_alternative<CancelledBeforeStart>(done.outcome));
        BOOST_CHECK_EQUAL(f.drive.outstanding(), 2U);
        ++callbacks;
    });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(cancelled));
    BOOST_CHECK(std::get<AcceptedTask>(cancelled).handle->cancelBeforeStart() == CancelBeforeStartResult::Cancelled);
    BatchStopSignal signal;
    auto stopped = f.drive.submit(*f.admin, TrashNodesBatch{ selected, signal }, [&](TaskCompletion<Reply> done) {
        auto reply = take(std::move(std::get<Result<Reply>>(done.outcome)));
        BOOST_CHECK(std::get<BatchUnexecuted>(reply[0].outcome).reason == BatchStop::ServiceUnavailable);
        ++callbacks;
    });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(stopped));
    signal.requestStop();
    auto full = f.drive.submit(*f.admin, TrashNodeCommand{ node.metadata.id, selected.items()[0].expected },
                               [](auto) { BOOST_FAIL("rejected request completed"); });
    BOOST_REQUIRE(std::holds_alternative<SubmitError>(full));
    BOOST_CHECK(std::get<SubmitError>(full) == SubmitError::QueueFull);
    gate.open();
    BOOST_REQUIRE(anof::test::waitFor(f.loop, [&] { return callbacks == 2; }));
    BOOST_CHECK_EQUAL(f.drive.outstanding(), 0U);
    f.reopen();
    BOOST_CHECK(f.node(node.metadata.id).metadata.parentId == f.personal->rootNodeId);
}
