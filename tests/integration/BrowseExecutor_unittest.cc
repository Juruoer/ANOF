// 检查浏览任务的准入、取消及写入异常后的完成通知。

#define BOOST_TEST_MODULE BrowseExecutorIntegration
#include <anof/runtime/BrowseExecutor.h>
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
    BrowseExecutor drive{ loop, metadata, 2 };
    void start(bool brokenIds = false) {
        resources = {};
        bool ready = false;
        BOOST_REQUIRE(metadata.start([this, brokenIds]() -> Result<MetadataWorkerResources> {
            auto r = makeInstanceMetadataResources(root / ".anof/metadata.sqlite3");
            if (!r) return r.error();
            if (brokenIds) {
                struct ThrowingIds : NodeIdGenerator { Result<NodeId> next() override { throw std::runtime_error("injected id failure"); } };
                r.value().nodeIds = std::make_unique<ThrowingIds>();
            }
            return std::move(r).value(); }, [&](auto r) {BOOST_REQUIRE(r); ready = true; }));
        BOOST_REQUIRE(anof::test::waitFor(loop, [&] { return ready; }));
    }
    ~Runtime() {
        drive.requestStop();
        metadata.requestStop();
        if (!anof::test::waitFor(loop, [&] { return metadata.snapshot().state == MetadataExecutorState::Stopped && drive.stopped(); })) std::terminate();
    }
    template <class T, class C>
    Result<T> run(C c) {
        std::optional<Result<T>> result;
        auto task = drive.submit(*admin, std::move(c), [&](TaskCompletion<T> completed) {
            BOOST_REQUIRE(std::holds_alternative<Result<T>>(completed.outcome));
            result.emplace(std::move(std::get<Result<T>>(completed.outcome)));
        });
        BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(task));
        BOOST_CHECK(!result);
        BOOST_REQUIRE(anof::test::waitFor(loop, [&] { return result.has_value(); }));
        return std::move(*result);
    }
};

/// 阻塞工作线程，让测试在浏览任务仍排队时发出取消。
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

// 所有浏览命令共用元数据线程，停机须等已接纳任务完成。
BOOST_AUTO_TEST_CASE(all_commands_share_worker_and_shutdown_drains) {
    Runtime f;
    auto upload = f.publish(f.createUpload(f.personal->rootNodeId, "source"));
    auto file = f.node(*upload.resultNodeId);
    auto trash = take(f.service().execute(*f.admin, TrashNodeCommand{ file.metadata.id, NodeCondition{ file.metadata.id, file.metadata.revision } }));
    f.start();
    take(f.run<BrowseNodePage>(BrowseChildrenCommand{ { kNodeOrder, {}, {} }, f.personal->rootNodeId }));
    take(f.run<BrowseNodePage>(BrowseSearchCommand{ { kNodeOrder, {}, {} }, f.personal->id, SearchText::parse("source").value() }));
    take(f.run<BrowseUserPage>(BrowseUsersCommand{ kUserOrder, {}, {} }));
    take(f.run<InviteListingPage>(BrowseInvitesCommand{ kInviteOrder, {}, {} }));
    take(f.run<BrowseUploadPage>(BrowseUploadsCommand{ kUploadOrder, {}, {} }));
    take(f.run<UploadHistoryView>(GetUploadHistoryCommand{ upload.id }));
    take(f.run<UploadHistoryView>(FindUploadHistoryCommand{ upload.clientUploadId }));
    take(f.run<UploadHistoryVisibility>(HideUploadHistoryCommand{ upload.id }));
    take(f.run<BrowseTrashPage>(BrowseTrashCommand{ { kTrashOrder, {}, {} }, f.personal->id, {} }));
    take(f.run<HistoricalTrashView>(GetHistoricalTrashCommand{ trash.entry.id }));
    auto restored = take(f.run<NodeDetails>(RestoreOriginalPathCommand{ trash.entry.id, TrashCondition{ trash.entry.id, trash.entry.revision } }));
    BOOST_CHECK(restored.metadata.id == file.metadata.id);
    BOOST_CHECK_EQUAL(f.drive.outstanding(), 0);
}

// 取消和回调异常不能绕过容量上限或遗失任务名额。
BOOST_AUTO_TEST_CASE(capacity_cancel_and_callback_exception_keep_retirement_bounded) {
    Gate gate;
    Runtime f;
    ReleaseGate release{ gate };
    f.start();
    auto blocker = f.metadata.submitOperation([&](auto&) -> Result<void> {gate.entered = true; gate.future.wait(); return {}; }, [](auto) {});
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(blocker));
    BOOST_REQUIRE(anof::test::waitFor(f.loop, [&] { return gate.entered.load(); }));
    BrowseSearchCommand command{ { kNodeOrder, {}, {} }, f.personal->id, SearchText::parse("x").value() };
    unsigned delivered = 0;
    auto first = f.drive.submit(*f.admin, command, [&](TaskCompletion<BrowseNodePage> c) {
        BOOST_CHECK(std::holds_alternative<CancelledBeforeStart>(c.outcome));
        ++delivered;
    });
    auto second = f.drive.submit(*f.admin, command, [&](TaskCompletion<BrowseNodePage> c) {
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

// 写入异常按提交未知交付，处理后仍可复用名额。
BOOST_AUTO_TEST_CASE(write_exception_is_unknown_and_does_not_leak_capacity) {
    Runtime f;
    auto parent = f.mkdir(*f.admin, *f.personal, f.personal->rootNodeId, "parent");
    auto node = f.mkdir(*f.admin, *f.personal, parent.metadata.id, "folder");
    auto trash = take(f.service().execute(*f.admin, TrashNodeCommand{ node.metadata.id, NodeCondition{ node.metadata.id, node.metadata.revision } }));
    take(f.service().execute(*f.admin, UpdateNodeCommand{ parent.metadata.id, NodeCondition{ parent.metadata.id, f.node(parent.metadata.id).metadata.revision }, {}, "elsewhere" }));
    f.start(true);
    auto result = f.run<NodeDetails>(RestoreOriginalPathCommand{ trash.entry.id, TrashCondition{ trash.entry.id, trash.entry.revision } });
    BOOST_REQUIRE(!result);
    BOOST_CHECK(result.error().code == ErrorCode::CommitOutcomeUnknown);
    take(f.run<HistoricalTrashView>(GetHistoricalTrashCommand{ trash.entry.id }));
    BOOST_CHECK_EQUAL(f.drive.outstanding(), 0);
}

// 正在执行的写事务拒绝取消，停止期间仍须交付结果。
BOOST_AUTO_TEST_CASE(running_write_rejects_cancellation_and_finishes_during_stop) {
    Gate gate;
    Runtime f;
    ReleaseGate release{ gate };
    auto upload = f.publish(f.createUpload(f.personal->rootNodeId, "file"));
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
    auto task = f.drive.submit(*f.admin, HideUploadHistoryCommand{ upload.id },
                               [&](TaskCompletion<UploadHistoryVisibility> c) {
                                   BOOST_REQUIRE(std::holds_alternative<Result<UploadHistoryVisibility>>(c.outcome));
                                   auto result = take(std::move(std::get<Result<UploadHistoryVisibility>>(c.outcome)));
                                   BOOST_CHECK(result.hiddenAt.has_value());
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
    auto read = take(dynamic_cast<BrowseMetadataStore&>(f.store()).beginBrowseRead());
    BOOST_CHECK(take(read->uploadHistory().visibility(upload.userId, upload.id)).hiddenAt.has_value());
}
