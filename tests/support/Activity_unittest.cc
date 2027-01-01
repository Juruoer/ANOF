// 检查来源所有权、事件视角和翻页边界、异步提交及存储差值。
#define BOOST_TEST_MODULE AnofActivity
#include <anof/application/identity/IdentityCommands.h>
#include <anof/application/ports/ServerInfo.h>
#include <tests/persistence_contract/ActivitySamples.h>
#include <tests/support/ActivityFixture.h>

#include <boost/test/unit_test.hpp>
#include <limits>
#include <memory>
#include <set>
#include <string>

using namespace anof;
using namespace anof::testing;

// 来源名按字节限制，命令离开原始请求后仍持有有效名称和规范化地址。
BOOST_AUTO_TEST_CASE(login_origin_owns_checked_input) {
    ActivityFixture f;
    std::string label(61, 'a');
    label += "测";
    auto name = ClientName::parse(label);
    BOOST_REQUIRE(name);
    BOOST_CHECK(!ClientName::parse(label + "x"));
    for (auto bad : { "", "a\n", "\xc0\x80", "\xc2\x80" }) BOOST_CHECK(!ClientName::parse(bad));
    LoginCommand cmd{ LoginName::parse("alice").value(), PasswordInput::parse("Test123456789!").value(), CredentialMode::Cookie, f.desktop.source, { name.value(), {} } };
    label.clear();
    BOOST_CHECK_EQUAL(cmd.client.name->value().size(), 64U);
    BOOST_CHECK(AuthenticationSource::ipv6(cmd.source.bytes()) == cmd.source);
    BOOST_CHECK(!(cmd.source == f.unknown.source));
    const ServerInfo info;
    BOOST_CHECK(!info.securityEvents && !info.adminAuditEvents && !info.storageStatistics);
}

// 相同微秒与表内序号仍有确定顺序，清理定位行和回拨不改变既有键的比较。
BOOST_AUTO_TEST_CASE(ordered_positions_and_bound_cursor) {
    ActivityFixture f;
    const auto rows = simultaneousEvents(f.now());
    BOOST_CHECK(rows[0].precedes(rows[1]) && rows[1].precedes(rows[2]));
    auto next = rows[0];
    next.sequence = ActivitySequence::from(2).value();
    BOOST_CHECK(next.precedes(rows[0]));
    BOOST_CHECK(!next.precedes(next));
    f.instant -= std::chrono::microseconds(1);
    next.at = f.now();
    BOOST_CHECK(rows[2].precedes(next));
    ActivityBinding b{ f.instance, f.first, ActivityScope::Member, f.second, {}, {}, {}, f.now(), rows[0].at + std::chrono::microseconds(1) };
    BOOST_CHECK(b.includes(f.now(), f.now()));
    BOOST_CHECK(!validActivityTime(UtcTime::min()));
    BOOST_CHECK(!validActivityTime(UtcTime::max()));
    BOOST_CHECK(validActivityTime(UtcTime{ std::chrono::seconds{ -62135596800LL } }));
    BOOST_CHECK(!validActivityTime(UtcTime{ std::chrono::seconds{ 253402300800LL } }));
    BOOST_CHECK(!b.includes(*b.to, f.now()));
    BOOST_CHECK(!b.includes(f.now(), rows[0].at));
    ActivityCursor c{ b, rows[1] };
    BOOST_CHECK(c.matches(b));
    auto bad = b;
    bad.viewer = f.second;
    BOOST_CHECK(!c.matches(bad));
    bad = b;
    bad.target = f.first;
    BOOST_CHECK(!c.matches(bad));
    bad = b;
    bad.scope = ActivityScope::Self;
    bad.target.reset();
    BOOST_CHECK(!c.matches(bad));
    bad = b;
    bad.limit = PageSize::from(1).value();
    BOOST_CHECK(!c.matches(bad));
    bad = b;
    bad.to = b.from;
    BOOST_CHECK(!bad.valid());
    bad = b;
    bad.type = ActivityType::LoginFailed;
    BOOST_CHECK(!c.matches(bad));
    BOOST_CHECK(!bad.valid(ActivitySource::Deletion));
}

// 逐项验证清单的可见性，管理员审计不能查询登录来源。
BOOST_AUTO_TEST_CASE(whitelists_distinguish_personal_and_administrative_events) {
    ActivityFixture f;
    ActivityBinding b{ f.instance, f.first, ActivityScope::Self, {}, {}, {}, {}, {}, {} };
    for (auto rule : kActivityRules) {
        b.type = rule.type;
        b.category = rule.category;
        b.scope = ActivityScope::Self;
        BOOST_CHECK_EQUAL(b.valid(rule.source), rule.personal);
        b.scope = ActivityScope::Admin;
        BOOST_CHECK_EQUAL(b.valid(rule.source), rule.administrative);
    }
    b.type = ActivityType::LoginFailed;
    b.category = ActivityCategory::Session;
    BOOST_CHECK(!b.valid());
    b.scope = ActivityScope::Self;
    b.related = f.second;
    BOOST_CHECK(!b.valid());
    b.related.reset();
    b.category = ActivityCategory::Quota;
    BOOST_CHECK(!b.valid());
}

// 未接纳不回调，接纳后的启动前取消通过原回调通知。
BOOST_AUTO_TEST_CASE(dispatch_rejection_and_late_completion) {
    ActivityFixture f;
    int calls = 0;
    struct Handle final : TaskHandle {
        bool cancelled = false;
        CancelBeforeStartResult cancelBeforeStart() noexcept override {
            if (cancelled) return CancelBeforeStartResult::AlreadyTerminal;
            cancelled = true;
            return CancelBeforeStartResult::Cancelled;
        }
        std::uint64_t id() const noexcept override { return 1; }
    };
    Completion<SecurityEventPage> receive = [&](TaskCompletion<SecurityEventPage> c) {
        ++calls;
        BOOST_CHECK_EQUAL(c.taskId, 1U);
        BOOST_CHECK(std::holds_alternative<CancelledBeforeStart>(c.outcome));
    };
    BOOST_CHECK(std::holds_alternative<SubmitError>(f.submit(f.invalid, SecurityEventsCommand{}, receive)));
    Completion<SecurityEventPage> pending;
    f.security = [&](RequestContext ctx, SecurityEventsCommand cmd, Completion<SecurityEventPage> cb) -> TaskSubmission {
        BOOST_CHECK(ctx.requestId == f.request);
        BOOST_CHECK(cmd.target == f.second);
        pending = std::move(cb);
        return AcceptedTask{ std::make_unique<Handle>() };
    };
    auto task = f.submit(f.invalid, SecurityEventsCommand{ {}, f.second }, receive);
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(task));
    BOOST_CHECK_EQUAL(calls, 0);
    auto& handle = *std::get<AcceptedTask>(task).handle;
    BOOST_REQUIRE(handle.cancelBeforeStart() == CancelBeforeStartResult::Cancelled);
    pending({ handle.id(), CancelledBeforeStart{} });
    BOOST_CHECK_EQUAL(calls, 1);
}

// 模拟复核不匹配和持久化故障，均不得凭空产生成功记录。
BOOST_AUTO_TEST_CASE(sample_writer_preserves_failure_and_original_subject) {
    ActivityFixture f;
    FailedLoginSample sample{ f.first, {}, f.request, f.now(), { CredentialMode::Bearer, f.unknown } };
    SampleWriter writer;
    writer.current = false;
    BOOST_CHECK(!writer.appendIfCurrent(sample).value());
    writer.current = true;
    writer.failure = ErrorCode::Retryable;
    BOOST_CHECK(!writer.appendIfCurrent(sample));
    BOOST_CHECK(!writer.written);
    writer.failure.reset();
    BOOST_CHECK(writer.appendIfCurrent(sample).value());
    BOOST_REQUIRE(writer.written);
    BOOST_CHECK(writer.written->subject == f.first);
}

// 明文和加密开销不同，移入回收树不改变共享引用的节省量。
BOOST_AUTO_TEST_CASE(reference_savings_are_logical_and_checked) {
    ActivityFixture f;
    BOOST_REQUIRE(StorageComposition{}.savings());
    for (bool encrypted : { false, true }) {
        auto s = sharedTreeSample(f.now(), encrypted);
        auto result = s.savings();
        BOOST_REQUIRE(result);
        BOOST_CHECK_EQUAL(result.value().savedBytes.value(), 65538);
        BOOST_CHECK_EQUAL(result.value().extraReferences.value(), 2);
        s.trash = {};
        s.content.sharedObjects = {};
        BOOST_REQUIRE(s.savings());
        BOOST_CHECK_EQUAL(s.savings().value().savedBytes.value(), 0);
        s.content.uniqueObjects = NodeCount::from(4).value();
        BOOST_CHECK(!s.savings());
    }
    auto s = sharedTreeSample(f.now(), true);
    s.live.directories = NodeCount::from(kInstanceNodeLimit).value();
    BOOST_CHECK(!s.savings());
    s = sharedTreeSample(f.now(), true);
    s.ledger.retained = ByteCount::from(66321).value();
    BOOST_CHECK(!s.savings());
    s = sharedTreeSample(f.now(), false);
    s.uploads.confirmed = ByteCount::from(5).value();
    BOOST_CHECK(!s.savings());
    s = sharedTreeSample(f.now(), false);
    s.live.logicalBytes = ByteCount::from(std::numeric_limits<std::int64_t>::max()).value();
    BOOST_CHECK(!s.savings());
}

// 从父链识别回收成员，独立核对两个空间的引用数和同散列不同对象。
BOOST_AUTO_TEST_CASE(tree_seed_counts_references_across_spaces) {
    ActivityFixture f;
    const auto seed = sharedTreeSeed(f.first, f.second, f.now());
    std::set<NodeId> removed;
    std::set<BlobId> objects;
    std::size_t files = 0;
    for (const auto& row : seed.nodes) {
        if (row.trashed || (row.metadata.parentId && removed.count(*row.metadata.parentId))) removed.insert(row.metadata.id);
        if (row.blobId) {
            ++files;
            objects.insert(*row.blobId);
        }
    }
    BOOST_CHECK_EQUAL(files, 5U);
    BOOST_CHECK_EQUAL(removed.size(), 4U);
    // 公共根由管理员创建，同样占用其公共贡献名额。
    BOOST_CHECK_EQUAL(seed.quotas.at(3).state.used.nodes.value(), 1);
    BOOST_CHECK_EQUAL(objects.size(), 3U);
    BOOST_CHECK(seed.blobs[0].sha256 == seed.blobs[1].sha256);
    BOOST_CHECK(seed.blobs[0].id != seed.blobs[1].id);
}
