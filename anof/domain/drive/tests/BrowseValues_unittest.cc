// 验证路径、排序键和分页游标不能在不同查询之间混用。

#define BOOST_TEST_MODULE AnofBrowseValues
#include <anof/application/browse/BrowseCommands.h>
#include <anof/application/maintenance/BrowseInitialization.h>
#include <anof/application/ports/CursorAuthenticator.h>

#include <boost/test/unit_test.hpp>

using namespace anof;
namespace {
const auto id = NodeId::parse("00000000-0000-4000-8000-000000000001").value();
}
// 保留合法路径分段并拒绝逃离当前空间的表示。
BOOST_AUTO_TEST_CASE(paths_preserve_segments_and_reject_escape) {
    BOOST_CHECK_EQUAL(SpacePath::parse({}).value().display(), "/");
    auto path = SpacePath::parse({ "A", "中文", "file.txt" });
    BOOST_REQUIRE(path);
    BOOST_CHECK_EQUAL(path.value().display(), "/A/中文/file.txt");
    for (const auto* name : { "", ".", "..", "a/b", "a\\b", "a\nb" })
        BOOST_CHECK(!SpacePath::parse({ name }));
    BOOST_CHECK(!SpacePath::parse({ std::string("bad\0name", 8) }));
    BOOST_CHECK(!SpacePath::parse({ std::string("\xff") }));
    BOOST_CHECK(SpacePath::parse(std::vector<std::string>(128, std::string(255, 'a'))));
    BOOST_CHECK(!SpacePath::parse(std::vector<std::string>(129, "a")));
}
// 空值、数字和文本不能作为同一种排序键使用。
BOOST_AUTO_TEST_CASE(sort_keys_keep_null_numeric_and_text_distinct) {
    BOOST_CHECK(validateListingKey(NodeSort::Size, std::monostate{}));
    BOOST_CHECK(!validateListingKey(TrashSort::Size, std::monostate{}));
    BOOST_CHECK(!validateListingKey(NodeSort::Size, std::string("1024")));
    BOOST_CHECK(!validateListingKey(NodeSort::Size, std::int64_t{ -1 }));
    BOOST_CHECK(validateListingKey(NodeSort::Size, INT64_MAX));
    BOOST_CHECK(validateListingKey(UploadSort::CompletedAt, std::monostate{}));
    BOOST_CHECK(validateListingKey(InviteSort::RevokedAt, std::monostate{}));
    BOOST_CHECK(!validateListingKey(InviteSort::CreatedAt, std::monostate{}));
    BOOST_CHECK(!validateListingKey(UserSort::Login, std::string("Admin")));
    BOOST_CHECK(validateListingKey(UserSort::Login, std::string("admin")));
    BOOST_CHECK(!validateListingKey(UploadSort::Status, std::int64_t{ 5 }));
    NodeWindow window{ kNodeOrder, PageSize::from(100).value(), ListingPosition<NodeId>{ std::string("a"), id } };
    BOOST_CHECK(validateListingWindow(window));
    window.order.direction = static_cast<SortDirection>(17);
    BOOST_CHECK(!validateListingWindow(window));
    window.order = { static_cast<NodeSort>(17), SortDirection::Ascending };
    window.after.reset();
    BOOST_CHECK(!validateListingWindow(window));
}
// 展示顺序由状态语义决定，不能依赖枚举的底层值。
BOOST_AUTO_TEST_CASE(status_ranks_do_not_follow_enum_storage_order) {
    BOOST_CHECK_EQUAL(userRoleRank(UserRole::Administrator).value(), 0);
    BOOST_CHECK_EQUAL(userRoleRank(UserRole::Member).value(), 1);
    BOOST_CHECK_EQUAL(userStatusRank(true), 0);
    BOOST_CHECK(uploadStatusRank(UploadState::Ready, false).value() == UploadStatusRank::Active);
    BOOST_CHECK(uploadStatusRank(UploadState::Ready, true).value() == UploadStatusRank::NeedsAttention);
    BOOST_CHECK(uploadStatusRank(UploadState::Completed, false).value() == UploadStatusRank::Completed);
    BOOST_CHECK(!uploadStatusRank(static_cast<UploadState>(99), false));
    const auto user = UserId::parse(id.toString()).value();
    InviteInfo invite{ InviteId::parse(id.toString()).value(), user, UtcTime{}, UtcTime(std::chrono::seconds(10)), InviteUseLimit::from(1).value(), InviteUseCount::from(0).value(), {} };
    BOOST_CHECK(inviteStatusRank(invite, UtcTime{}) == InviteStatusRank::Valid);
    invite.usedCount = InviteUseCount::from(1).value();
    BOOST_CHECK(inviteStatusRank(invite, UtcTime{}) == InviteStatusRank::Exhausted);
    BOOST_CHECK(inviteStatusRank(invite, invite.expiresAt) == InviteStatusRank::Expired);
    invite.revokedAt = UtcTime{};
    BOOST_CHECK(inviteStatusRank(invite, invite.expiresAt) == InviteStatusRank::Revoked);
}
// 更换用户、查询条件或作用范围后不能复用原游标。
BOOST_AUTO_TEST_CASE(cursor_binding_rejects_cross_user_query_and_scope) {
    ListingBinding expected{ InstanceId::parse(id.toString()).value(), UserId::parse(id.toString()).value(), ListingScope::Search, SpaceId::parse(id.toString()).value(), {}, {}, SearchText::parse("file").value(), {} };
    BOOST_CHECK(validateListingBinding(expected, expected));
    auto changed = expected;
    changed.search = SearchText::parse("other").value();
    BOOST_CHECK(!validateListingBinding(changed, expected));
    changed = expected;
    changed.user = UserId::parse("00000000-0000-4000-8000-000000000002").value();
    BOOST_CHECK(!validateListingBinding(changed, expected));
    changed = expected;
    changed.scope = ListingScope::Children;
    BOOST_CHECK(!validateListingBinding(changed, expected));
    changed = expected;
    changed.root = id;
    BOOST_CHECK(!validateListingBinding(changed, expected));
    changed = expected;
    changed.inviteAsOf = UtcTime{};
    BOOST_CHECK(!validateListingBinding(changed, expected));
}
// 已签名游标仍须匹配本次排序方向和分页大小。
BOOST_AUTO_TEST_CASE(signed_cursor_order_and_limit_must_match_the_request) {
    ListingBinding binding{ InstanceId::parse(id.toString()).value(), UserId::parse(id.toString()).value(), ListingScope::Children, SpaceId::parse(id.toString()).value(), id, {}, {}, {} };
    const auto limit = PageSize::from(100).value();
    BrowsePageCommand<NodeSort, NodeId> command{ kNodeOrder, limit,
                                                 BoundListingCursor<NodeSort, NodeId>{ binding, kNodeOrder, limit, { std::string("a"), id } } };
    BOOST_REQUIRE(checkedListingWindow(command, binding));
    command.size = PageSize::from(50).value();
    BOOST_CHECK(!checkedListingWindow(command, binding));
    command.size = limit;
    command.order.direction = SortDirection::Descending;
    BOOST_CHECK(!checkedListingWindow(command, binding));
    command.order = { NodeSort::UpdatedAt, SortDirection::Ascending };
    BOOST_CHECK(!checkedListingWindow(command, binding));
}
