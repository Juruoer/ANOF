// 在接入真实调度和存储前验证配置边界、会话回执、定位读取与共享样本。
#define BOOST_TEST_MODULE SessionPreview
#include <anof/application/identity/IdentityCommands.h>
#include <anof/application/ports/InstancePreparation.h>
#include <anof/application/ports/ServerInfo.h>
#include <tests/support/PreviewInputFixture.h>
#include <tests/support/SessionManagementFixture.h>

#include <boost/test/unit_test.hpp>
#include <chrono>
#include <limits>
#include <string>
#include <variant>

using namespace anof;
using namespace anof::testing;
using namespace std::chrono_literals;

// 签发时刻决定固定到期时间，UTC 上界不允许溢出。
BOOST_AUTO_TEST_CASE(session_limits_and_expiry) {
    auto policy = InstanceConfiguration{}.sessions;
    BOOST_TEST(policy.maxActivePerUser.value() == 32);
    BOOST_TEST(policy.lifetimeDays.value() == 7);
    BOOST_CHECK(policy.expiresAt(UtcTime{}).value() == UtcTime{} + 168h);
    BOOST_CHECK(!ActiveSessionLimit::from(0));
    BOOST_CHECK(ActiveSessionLimit::from(128));
    BOOST_CHECK(!ActiveSessionLimit::from(129));
    BOOST_CHECK(!SessionLifetimeDays::from(0));
    BOOST_CHECK(!SessionLifetimeDays::from(366));
    policy.lifetimeDays = SessionLifetimeDays::from(365).value();
    BOOST_CHECK(policy.expiresAt(UtcTime::max() - 8760h).value() == UtcTime::max());
    BOOST_CHECK(!policy.expiresAt(UtcTime::max() - 8760h + 1us));
}

// 非零起点与原文末尾按块定位，跳过的逻辑距离不占读取次数。
BOOST_AUTO_TEST_CASE(aligned_probe_and_sparse_tail) {
    PreviewInputFixture input;
    input.logicalSize = FileLength::from(kMaxFileBytes - 7).value();
    std::string block(kPreviewProbeBytes, 0);
    input.onRead = [&block](PreviewRead part) -> Result<std::string_view> { return std::string_view(block).substr(0, part.count()); };
    PreviewBudget budget(input);
    BOOST_REQUIRE(budget.sample(kMaxFileBytes - 8));
    BOOST_REQUIRE_EQUAL(input.reads.size(), 1U);
    BOOST_TEST(input.reads.front().count() == kPreviewProbeBytes - 7);
    BOOST_TEST(input.reads.front().offset().value() == kMaxFileBytes - 32768);
    BOOST_CHECK(!PreviewRead::covering(input.size(), kMaxFileBytes - 7));
    BOOST_CHECK(!PreviewRead::covering(input.size(), std::numeric_limits<std::uint64_t>::max()));
    BOOST_CHECK(!PreviewRead::covering(FileLength{}, 0));
}

// 总块数、深度、结构数和轨道数分别卡在约定上限，超限不得再读。
BOOST_AUTO_TEST_CASE(shared_probe_limits) {
    PreviewInputFixture input;
    input.bytes = previewMp3(83336);
    PreviewBudget budget(input);
    for (int i = 0; i < 16; ++i)
        BOOST_CHECK(std::holds_alternative<std::string_view>(budget.sample(0).value()));
    BOOST_CHECK(std::holds_alternative<PreviewUnsupported>(budget.sample(0).value()));
    BOOST_TEST(input.reads.size() == 16U);
    BOOST_CHECK(!budget.enter(9));
    for (int i = 0; i < 64; ++i) BOOST_REQUIRE(budget.enter(8, true));
    BOOST_CHECK(!budget.enter(2, true));
    for (int i = 64; i < 1024; ++i) BOOST_REQUIRE(budget.enter(1));
    BOOST_CHECK(!budget.enter(1));
}

// 迟到但成功的读取耗尽预算，迟到的存储故障及短读仍需报告真实原因。
BOOST_AUTO_TEST_CASE(short_read_and_deadline) {
    PreviewInputFixture input;
    input.logicalSize = FileLength::from(2).value();
    input.latency = 500ms;
    input.onRead = [](PreviewRead) -> Result<std::string_view> { return std::string_view("ok"); };
    PreviewBudget slow(input);
    BOOST_CHECK(std::holds_alternative<PreviewUnsupported>(slow.sample(0).value()));
    BOOST_CHECK(!slow.enter(1));
    input.onRead = [](PreviewRead) -> Result<std::string_view> { return std::string_view("x"); };
    BOOST_CHECK(PreviewBudget(input).sample(0).error().code == ErrorCode::IntegrityError);
    input.onRead = [](PreviewRead) -> Result<std::string_view> { return ErrorCode::StorageFull; };
    BOOST_CHECK(PreviewBudget(input).sample(0).error().code == ErrorCode::StorageFull);
}

// 验证共享夹具确实将关键字段放在首块之外，避免退化成首部即可识别的样本。
BOOST_AUTO_TEST_CASE(media_fixture_offsets) {
    BOOST_TEST(previewMp3(627498).find("\xff\xfb") == 627508U);
    for (bool qt : { false, true }) BOOST_CHECK(previewMovie(qt, 1048576).find("vide") > 1048576U);
    BOOST_CHECK(previewJpeg().find("\xff\xc0") > kPreviewProbeBytes);
    BOOST_CHECK(previewWave().find("fmt ") > kPreviewProbeBytes);
    BOOST_CHECK(previewUtf16(u"A", true) == std::string("\xff\xfe\x41\0", 4));
    BOOST_CHECK(previewUtf16(u"A", false) == std::string("\xfe\xff\0\x41", 4));
}

// 非默认时长和响应滞留都必须反映在 Cookie 的剩余整秒中。
BOOST_AUTO_TEST_CASE(cookie_uses_remaining_lifetime) {
    const auto id = UserId::parse("00000000-0000-4000-8000-000000000001").value();
    UserProfile user{ id, LoginName::parse("tester").value(), DisplayName::parse("test").value(), UserRole::Member, true, AuthEpoch{}, Revision{}, {}, {} };
    LoginResult issued{ SecretToken::session(std::string(43, 'A')).value(), UtcTime{} + 24h, user };
    BOOST_TEST(issued.remainingSeconds(UtcTime{} + 1us) == 86399);
    BOOST_TEST(issued.remainingSeconds(UtcTime{} + 24h) == 0);
    BOOST_TEST(issued.remainingSeconds(UtcTime{} + 25h) == 0);
}

// 各个调度入口互不替代，提交指定目标时原样转交当前凭据和会话 ID。
BOOST_AUTO_TEST_CASE(session_dispatch_preserves_target_and_caller) {
    const auto id = SessionId::parse("00000000-0000-4000-8000-000000000002").value();
    const RequestContext ctx{ { SessionDigest({ 1 }), CredentialMode::Cookie }, RequestId::parse("00000000-0000-4000-8000-000000000003").value() };
    SessionManagementFixture dispatcher;
    bool submitted = false;
    dispatcher.revoke = [&submitted, ctx, id](RequestContext caller, RevokeSessionCommand cmd, Completion<void>) -> TaskSubmission {
        submitted = true;
        BOOST_CHECK(caller.requestId == ctx.requestId);
        BOOST_CHECK(caller.credential.digest == ctx.credential.digest && caller.credential.mode == CredentialMode::Cookie);
        BOOST_CHECK(cmd.target == id);
        return SubmitError::Stopping;
    };
    BOOST_CHECK(std::get<SubmitError>(dispatcher.submit(ctx, ListSessionsCommand{}, {})) == SubmitError::QueueFull);
    BOOST_CHECK(std::get<SubmitError>(dispatcher.submit(ctx, RevokeOtherSessionsCommand{}, {})) == SubmitError::QueueFull);
    BOOST_CHECK(!submitted);
    BOOST_CHECK(std::get<SubmitError>(dispatcher.submit(ctx, RevokeSessionCommand{ id }, {})) == SubmitError::Stopping);
    BOOST_CHECK(submitted);
}
