// 验证子树操作、节点计量、回收与内容清理的前置条件。

#define BOOST_TEST_MODULE AnofDrivePolicy
#include <anof/application/drive/DriveCommands.h>
#include <anof/application/ports/DirectoryCopyRepository.h>
#include <anof/domain/drive/Blob.h>
#include <anof/domain/transfer/Storage.h>
#include <anof/domain/transfer/TransferPolicy.h>

#include <boost/test/unit_test.hpp>
#include <type_traits>
using namespace anof;
namespace {
template <class T>
T id(int n = 1) {
    auto text = std::string("10000000-0000-4000-8000-000000000000");
    const char* hex = "0123456789abcdef";
    for (int i = 35; n && i >= 24; --i, n /= 16) text[static_cast<std::size_t>(i)] = hex[n % 16];
    return T::parse(text).value();
}
NodeCount count(std::int64_t n) { return NodeCount::from(n).value(); }
ByteCount bytes(std::int64_t n) { return ByteCount::from(n).value(); }
UtcTime time(std::int64_t n) { return UtcTime{ std::chrono::microseconds{ n } }; }
TreeMember directory(int n, std::optional<NodeId> parent, int user = 1) {
    return { { { id<NodeId>(n), id<SpaceId>(), parent, "name" + std::to_string(n), id<UserId>(user), {}, time(1), time(2) }, DirectoryContent{} }, {} };
}
TreeSnapshot tree() { return { id<NodeId>(2), { directory(2, id<NodeId>(1)), directory(3, id<NodeId>(2)) } }; }
}  // namespace
static_assert(!std::is_convertible_v<TrashId, NodeId>);
// 节点增减必须整体合法，零变化不能推进账本版本。
BOOST_AUTO_TEST_CASE(node_capacity_transitions_are_atomic_checked_and_zero_is_noop) {
    NodeAccounting n{ count(99999), {}, {} };
    auto reserved = reserveNodes(n, count(1));
    BOOST_REQUIRE(reserved);
    auto denied = chargeNodes(reserved.value(), count(1));
    BOOST_REQUIRE(!denied);
    BOOST_CHECK(denied.error().code == ErrorCode::NodeLimitReached);
    auto published = publishNodes(reserved.value(), count(1));
    BOOST_REQUIRE(published);
    BOOST_CHECK_EQUAL(published.value().used.value(), 100000);
    BOOST_CHECK_EQUAL(published.value().reserved.value(), 0);
    BOOST_CHECK(!publishNodes(published.value(), count(1)));
    BOOST_CHECK(!releaseUsedNodes(n, count(100000)));
    auto same = chargeNodes(n, count(0));
    BOOST_REQUIRE(same);
    BOOST_CHECK(same.value().revision == n.revision);
    n.revision = Revision::from(INT64_MAX).value();
    BOOST_CHECK(!chargeNodes(n, count(1)));
    BOOST_CHECK(!releaseReservedNodes({ count(100001), {}, {} }, count(0)));
}
// 按字面搜索并限制输入长度，续页时不能更换查询条件。
BOOST_AUTO_TEST_CASE(search_is_literal_utf8_bounded_and_cursor_bound) {
    BOOST_CHECK(validateQueryBudget(QueryBudget{}));
    QueryBudget unlimited;
    unlimited.elapsed = std::chrono::milliseconds{ 0 };
    BOOST_CHECK(!validateQueryBudget(unlimited));
    for (auto text : { "%_\\/", ".", "..", " ", "中文" }) BOOST_CHECK(SearchText::parse(text));
    for (auto text : { std::string{}, std::string(129, 'x'), std::string("a\0b", 3), std::string("\xc0\x80", 2), std::string("\xc2\x80", 2) })
        BOOST_CHECK(!SearchText::parse(text));
    BOOST_CHECK(!validateDriveCommand(UpdateNodeCommand{ id<NodeId>(), NodeCondition{ id<NodeId>(), {} }, {}, {} }));
}
// 同时核对子树结构、操作者权限、目标位置及规模上限。
BOOST_AUTO_TEST_CASE(tree_integrity_permissions_destination_and_limits) {
    auto t = tree();
    auto summary = summarizeTree(t);
    BOOST_REQUIRE(summary);
    BOOST_CHECK_EQUAL(summary.value().height, 1);
    BOOST_CHECK_EQUAL(summary.value().total.nodes.value(), 2);
    Space space{ id<SpaceId>(), SpaceKind::Public, {}, id<NodeId>(1) };
    Principal member{ id<UserId>(), UserRole::Member, {} };
    BOOST_CHECK(requireTreeMutation(member, space, t));
    t.members[1].node.metadata.createdBy = id<UserId>(2);
    BOOST_CHECK(!requireTreeMutation(member, space, t));
    member.role = UserRole::Administrator;
    BOOST_CHECK(requireTreeMutation(member, space, t));
    DirectoryPath path{ directory(1, {}).node.metadata };
    BOOST_CHECK(validateTreeDestination(t, path));
    path.push_back(t.members[0].node.metadata);
    auto cycle = validateTreeDestination(t, path);
    BOOST_REQUIRE(!cycle);
    BOOST_CHECK(cycle.error().code == ErrorCode::DirectoryCycle);
    t.members[1].node.metadata.parentId = id<NodeId>(99);
    BOOST_CHECK(!summarizeTree(t));
    t = tree();
    t.members.push_back(t.members[1]);
    BOOST_CHECK(!summarizeTree(t));
    t = { id<NodeId>(2), { directory(2, id<NodeId>(1)) } };
    for (int i = 3; i <= 1001; ++i) t.members.push_back(directory(i, id<NodeId>(2)));
    BOOST_REQUIRE(summarizeTree(t));
    t.members.push_back(directory(1002, id<NodeId>(2)));
    auto tooBig = summarizeTree(t);
    BOOST_REQUIRE(!tooBig);
    BOOST_CHECK(tooBig.error().code == ErrorCode::TreeLimitExceeded);
}
// 检查保留期和清理证据的顺序，仍有引用时不得回收。
BOOST_AUTO_TEST_CASE(retention_and_gc_require_ordered_evidence_and_no_references) {
    TrashEntry e{ id<TrashId>(),
                  id<SpaceId>(),
                  id<NodeId>(2),
                  id<NodeId>(1),
                  "x",
                  NodeKind::File,
                  id<UserId>(),
                  time(10),
                  trashExpiry(time(10)).value(),
                  {},
                  count(1),
                  bytes(3),
                  id<UserId>() };
    BOOST_REQUIRE(validateTrashEntry(e));
    BOOST_CHECK(!trashExpired(e, time(9)));
    BOOST_CHECK(trashExpired(e, e.expiresAt));
    BOOST_CHECK(!trashExpiry(time(INT64_MAX)));
    BlobRecord b{ { id<BlobId>(), FileLength::from(3).value(), Sha256::parse(std::string(64, 'a')).value() },
                  BlobState::Available,
                  time(1),
                  time(10),
                  {},
                  time(10),
                  {},
                  bytes(3),
                  {} };
    auto due = blobGcDeadline(time(10)).value();
    BOOST_CHECK(blobGcEligible(b, due, false, false));
    BOOST_CHECK(!blobGcEligible(b, due, true, false));
    BOOST_CHECK(!blobGcEligible(b, due, false, true));
    BOOST_CHECK(!blobGcEligible(b, time(9), false, false));
    b.state = BlobState::Deleting;
    BOOST_CHECK(!validateBlobRecord(b));
    b.deleteStartedAt = time(10);
    BOOST_CHECK(!validateBlobRecord(b));
    b.deleteStartedAt = due;
    b.updatedAt = due;
    BOOST_REQUIRE(validateBlobRecord(b));
    BOOST_CHECK(!blobGcEligible(b, due, false, false));
    BOOST_CHECK(!blobGcDeadline(time(INT64_MAX)));
}
// 释放节点的逻辑用量不代表底层内容已经删除。
BOOST_AUTO_TEST_CASE(logical_and_physical_release_are_distinct) {
    QuotaState q{ { bytes(10), count(10) }, { bytes(3), count(2) }, { bytes(2), count(1) } };
    auto released = releaseUsedQuota(q, { bytes(3), count(2) });
    BOOST_REQUIRE(released);
    BOOST_CHECK_EQUAL(released.value().reserved.bytes.value(), 2);
    BOOST_CHECK(!releaseUsedQuota(q, { bytes(4), {} }));
    StorageSnapshot storage{ bytes(10), bytes(3), bytes(2), {} };
    auto gc = releaseRetainedStorage(storage, bytes(3));
    BOOST_REQUIRE(gc);
    BOOST_CHECK_EQUAL(gc.value().retained.value(), 0);
    BOOST_CHECK_EQUAL(gc.value().reserved.value(), 2);
    BOOST_CHECK(!releaseRetainedStorage(gc.value(), bytes(3)));
}
// 已登记结果节点删除的完成记录不能抹去删除证据。
BOOST_AUTO_TEST_CASE(completed_upload_deletion_evidence_is_irreversible) {
    UploadTarget target{ id<NodeId>(), "f" };
    Upload u{ id<UploadId>(),
              id<UserId>(),
              id<OperationId>(),
              { id<SpaceId>(), target, FileLength::from(0).value(), {} },
              target,
              {},
              UploadState::Completed,
              {},
              Sha256::parse(std::string(64, 'a')).value(),
              id<BlobId>(),
              StagingLocation::Object,
              id<NodeId>(2),
              time(1),
              time(1),
              uploadExpiry(time(1), time(1)).value(),
              time(2),
              {},
              false,
              false,
              {},
              makeUploadDeadline(time(1), {}).value(),
              earliestForgetTime(time(2), UploadDays::from(7).value()).value() };
    BOOST_REQUIRE(validateUpload(u));
    auto after = u;
    after.generation = u.generation.add(1).value();
    after.resultDeletedAt = time(2);
    BOOST_REQUIRE(validateUploadReplacement(u, after));
    auto removed = after;
    removed.generation = after.generation.add(1).value();
    removed.resultDeletedAt.reset();
    BOOST_CHECK(!validateUploadReplacement(after, removed));
    after.resultDeletedAt = time(1);
    BOOST_CHECK(!validateUpload(after));
}

// 目标深度要计入整棵子树，共享内容的每个节点都占逻辑额度。
BOOST_AUTO_TEST_CASE(destination_depth_counts_subtree_and_shared_content_counts_each_node) {
    TreeSnapshot t{ id<NodeId>(500), { directory(500, id<NodeId>(1)) } };
    DirectoryPath path;
    for (int i = 1; i <= 128; ++i) path.push_back(directory(i, i == 1 ? std::optional<NodeId>{} : id<NodeId>(i - 1)).node.metadata);
    BOOST_REQUIRE(validateTreeDestination(t, path));
    t.members.push_back(directory(501, id<NodeId>(500)));
    auto deep = validateTreeDestination(t, path);
    BOOST_REQUIRE(!deep);
    BOOST_CHECK(deep.error().code == ErrorCode::DepthLimitExceeded);
    path.pop_back();
    BOOST_REQUIRE(validateTreeDestination(t, path));
    auto a = directory(502, id<NodeId>(500));
    a.node.content = FileContentMetadata{ bytes(7), {} };
    a.blobId = id<BlobId>();
    auto b = a;
    b.node.metadata.id = id<NodeId>(503);
    b.node.metadata.createdBy = id<UserId>(2);
    t.members.push_back(a);
    t.members.push_back(b);
    auto sum = summarizeTree(t);
    BOOST_REQUIRE(sum);
    BOOST_CHECK_EQUAL(sum.value().total.bytes.value(), 14);
    BOOST_CHECK_EQUAL(sum.value().byCreator.at(id<UserId>(2)).bytes.value(), 7);
    BOOST_CHECK(!sum.value().soleCreator);
}

// 复制计划必须分配新标识并在子节点之前列出父节点。
BOOST_AUTO_TEST_CASE(copy_plan_requires_fresh_ids_and_parent_first_members) {
    DirectoryCopyPlan plan{ tree(), { id<NodeId>(2), {} }, id<SpaceId>(9), { id<NodeId>(4), {} }, "copy", id<UserId>(3), time(3), { { id<NodeId>(2), id<NodeId>(5) }, { id<NodeId>(3), id<NodeId>(6) } } };
    BOOST_REQUIRE(validateDirectoryCopyPlan(plan));
    auto bad = plan;
    bad.mapping.pop_back();
    BOOST_CHECK(!validateDirectoryCopyPlan(bad));
    bad = plan;
    std::swap(bad.mapping.front(), bad.mapping.back());
    BOOST_CHECK(!validateDirectoryCopyPlan(bad));
    for (auto collision : { id<NodeId>(2), id<NodeId>(4), id<NodeId>(5) }) {
        bad = plan;
        bad.mapping.back().destination = collision;
        BOOST_CHECK(!validateDirectoryCopyPlan(bad));
    }
    bad = plan;
    bad.destinationParent.id = id<NodeId>(3);
    BOOST_CHECK(validateDirectoryCopyPlan(bad).error().code == ErrorCode::DirectoryCycle);
    bad = plan;
    bad.expected.revision = Revision::from(2).value();
    BOOST_CHECK(validateDirectoryCopyPlan(bad).error().code == ErrorCode::PreconditionFailed);
}
