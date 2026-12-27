// 核对邀请可见性、隐藏时间和失效判断。

#define BOOST_TEST_MODULE AnofInviteHistory
#include <anof/application/batch/BatchProgress.h>
#include <anof/application/ports/InviteProtection.h>
#include <anof/domain/identity/LoginPolicy.h>
#include <tests/support/InviteHistoryFixture.h>

#include <boost/test/unit_test.hpp>
#include <set>

using namespace anof;
using namespace anof::testing;

static_assert(!std::is_copy_constructible_v<RevealedInvite>);
static_assert(!std::is_abstract_v<InviteHistoryDispatcherFixture>);
static_assert(SealedInvite::Bytes{}.size() == 96);

// 排序键相同的样本须能按身份区分。
BOOST_AUTO_TEST_CASE(page_samples_share_a_sort_key_but_have_distinct_identities) {
    InviteSample sample;
    std::set<std::string> ids;
    for (unsigned i = 0; i < 201; ++i) {
        auto row = sample.pageRow(static_cast<std::uint8_t>(i));
        BOOST_CHECK(ids.insert(row.info.id.toString()).second);
        BOOST_CHECK(row.info.createdAt == sample.clock.now());
        BOOST_CHECK(row.sealed.has_value());
    }
}

// 只有密码正确且身份未变才返回禁用原因。
BOOST_AUTO_TEST_CASE(disabled_requires_correct_password_and_unchanged_identity) {
    InviteSample f;
    auto snapshot = [&] {
        auto hash = EncodedPasswordHash::parse("$argon2id$v=19$m=65536,t=2,p=1$" + std::string(22, 'A') + "$" +
                                                   std::string(43, 'A'),
                                               { 65536, 3, 1 });
        BOOST_REQUIRE(hash);
        return PasswordSnapshot{ f.admin, std::move(hash).value(), {}, {}, {}, false };
    };
    auto before = snapshot(), current = snapshot();
    auto rejected = [](Result<void> result, ErrorCode code = ErrorCode::InvalidCredentials) {
        BOOST_REQUIRE(!result);
        BOOST_CHECK(result.error().code == code);
    };
    rejected(checkLoginCredentials(true, nullptr, nullptr));
    rejected(checkLoginCredentials(true, &before, nullptr));
    rejected(checkLoginCredentials(false, &before, &current));
    rejected(checkLoginCredentials(true, &before, &current), ErrorCode::AccountDisabled);
    current.enabled = true;
    rejected(checkLoginCredentials(true, &before, &current));
    before.enabled = true;
    BOOST_CHECK(checkLoginCredentials(true, &before, &current));
    current.authEpoch = current.authEpoch.add(1).value();
    rejected(checkLoginCredentials(true, &before, &current));
    before.authEpoch = current.authEpoch;
    current.userRevision = current.userRevision.add(1).value();
    rejected(checkLoginCredentials(true, &before, &current));
    before.userRevision = current.userRevision;
    current.passwordVersion = current.passwordVersion.add(1).value();
    rejected(checkLoginCredentials(true, &before, &current));
    before.passwordVersion = current.passwordVersion;
    current.userId = UserId::parse("00000000-0000-4000-8000-000000000004").value();
    rejected(checkLoginCredentials(true, &before, &current));
}

// 按当前时间隐藏并保留首次操作时间。
BOOST_AUTO_TEST_CASE(hide_uses_current_time_and_preserves_first_timestamp) {
    InviteSample f;
    const auto invite = f.invitation();
    InviteHistoryRecord row{ invite.info, invite.digest, f.payload() };
    const auto bytes = f.payload().bytes();
    BOOST_CHECK(SealedInvite::decode(bytes.data(), bytes.size()));
    BOOST_CHECK(!SealedInvite::decode(nullptr, bytes.size()));
    BOOST_CHECK(!SealedInvite::decode(bytes.data(), bytes.size() - 1));
    BOOST_CHECK(!SealedInvite::decode(bytes.data(), bytes.size() + 1));
    BOOST_CHECK(!SealedInvite::from({}));
    BOOST_CHECK(!SealedInvite::from(SealedInvite::Bytes{ 2 }));
    BOOST_CHECK(!decideInviteHide(row, f.clock.now()));
    row.info.usedCount = InviteUseCount::from(1).value();
    f.clock.time = row.info.expiresAt - std::chrono::microseconds(1);
    auto denied = decideInviteHide(row, f.clock.now());
    BOOST_REQUIRE(!denied);
    BOOST_CHECK(denied.error().code == ErrorCode::InviteStillValid);
    auto expired = decideInviteHide(row, row.info.expiresAt);
    BOOST_REQUIRE(expired && expired.value().changed);
    row.history = HiddenInvite{ expired.value().hiddenAt };
    auto again = decideInviteHide(row, f.clock.now());
    BOOST_REQUIRE(again && !again.value().changed);
    BOOST_CHECK(again.value().hiddenAt == row.info.expiresAt);
    row.history = f.payload();
    row.info.usedCount = InviteUseCount::from(2).value();
    BOOST_CHECK(decideInviteHide(row, f.clock.now()));
    row.info.usedCount = {};
    row.info.revokedAt = f.clock.now();
    auto revoked = decideInviteHide(row, row.info.createdAt);
    BOOST_REQUIRE(revoked);
    BOOST_CHECK(revoked.value().hiddenAt == *row.info.revokedAt);
}

// 混合批次在提交不明时停止且保留先前结果。
BOOST_AUTO_TEST_CASE(mixed_hide_stops_on_commit_unknown_without_losing_prior_results) {
    std::vector<InviteTarget> ids;
    for (char suffix : std::string("1234"))
        ids.push_back({ InviteId::parse(std::string("00000000-0000-4000-8000-00000000000") + suffix).value() });
    HideInvitesBatch batch{ BatchItems<InviteTarget>::from(ids).value(), {} };
    BatchProgress<InviteId> progress(ids.size());
    progress.record(batch.targets, std::monostate{});
    progress.record(batch.targets, ErrorCode::InviteStillValid);
    progress.record(batch.targets, ErrorCode::CommitOutcomeUnknown);
    auto items = progress.take();
    BOOST_REQUIRE_EQUAL(items.size(), ids.size());
    for (std::size_t i = 0; i < ids.size(); ++i) BOOST_CHECK(items[i].id == ids[i].id);
    BOOST_CHECK(std::holds_alternative<std::monostate>(items[0].outcome));
    BOOST_CHECK(std::get<BatchRejected>(items[1].outcome).code == ErrorCode::InviteStillValid);
    BOOST_CHECK(std::holds_alternative<BatchCommitUnknown>(items[2].outcome));
    BOOST_CHECK(std::get<BatchUnexecuted>(items[3].outcome).reason == BatchStop::CommitUnknown);
}
