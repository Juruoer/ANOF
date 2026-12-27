// 验证管理员资源接口使用的类型和条件约束。

#define BOOST_TEST_MODULE AnofAdminResource
#include <tests/support/AdminResourceDispatcherFixture.h>

#include <boost/test/unit_test.hpp>
#include <limits>
#include <type_traits>

namespace anof::testing {
namespace {
QuotaDelta amount(std::int64_t bytes, std::int64_t nodes) {
    return { ByteCount::from(bytes).value(), NodeCount::from(nodes).value() };
}

InstanceSettings settings() {
    return { InstanceId::parse("00000000-0000-4000-8000-000000000001").value(),
             OperationId::parse("00000000-0000-4000-8000-000000000002").value(),
             UtcTime{}, UserLimit::from(8).value(), amount(10, 2), amount(20, 3), Revision{} };
}

// 默认额度要求两个范围都有节点限制并能区分损坏数据。
BOOST_AUTO_TEST_CASE(defaults_require_nodes_in_both_scopes_and_distinguish_bad_storage) {
    const auto limit = std::numeric_limits<std::int64_t>::max();
    BOOST_CHECK(QuotaDefaults::from(amount(0, 1), amount(limit, limit)));
    for (bool invalidPrivate : { true, false }) {
        auto row = settings();
        (invalidPrivate ? row.defaultPrivate : row.defaultContribution).nodes = NodeCount{};
        auto input = QuotaDefaults::from(row.defaultPrivate, row.defaultContribution);
        BOOST_REQUIRE(!input);
        BOOST_CHECK(input.error().code == ErrorCode::InvalidArgument);
        auto stored = quotaDefaultsView(row);
        BOOST_REQUIRE(!stored);
        BOOST_CHECK(stored.error().code == ErrorCode::IntegrityError);
    }
}

// 相等判断前先核对条件，只有实际修改才需要新版本。
BOOST_AUTO_TEST_CASE(conditions_precede_equality_and_only_changes_need_a_new_revision) {
    auto row = settings();
    const auto initial = quotaDefaultsView(row).value();
    auto wrong = initial.tag;
    wrong.instance = InstanceId::parse("00000000-0000-4000-8000-000000000003").value();
    auto foreign = planQuotaDefaultsChange(row, wrong, initial.value);
    BOOST_REQUIRE(!foreign);
    BOOST_CHECK(foreign.error().code == ErrorCode::PreconditionFailed);

    for (const auto& value : { QuotaDefaults::from(amount(0, 2), amount(20, 3)).value(),
                               QuotaDefaults::from(amount(10, 1), amount(20, 3)).value(),
                               QuotaDefaults::from(amount(10, 2), amount(0, 3)).value(),
                               QuotaDefaults::from(amount(10, 2), amount(20, 1)).value() }) {
        auto changed = planQuotaDefaultsChange(row, initial.tag, value);
        BOOST_REQUIRE(changed);
        BOOST_CHECK(changed.value().changed);
        BOOST_CHECK(changed.value().current.value == value);
        BOOST_CHECK(changed.value().current.tag.instance == row.instanceId);
        BOOST_CHECK_EQUAL(changed.value().current.tag.revision.value(), 2);
    }

    row.revision = Revision::from(std::numeric_limits<std::int64_t>::max()).value();
    auto stale = planQuotaDefaultsChange(row, initial.tag, initial.value);
    BOOST_REQUIRE(!stale);
    BOOST_CHECK(stale.error().code == ErrorCode::PreconditionFailed);
    auto latest = quotaDefaultsView(row).value();
    auto same = planQuotaDefaultsChange(row, latest.tag, latest.value);
    BOOST_REQUIRE(same);
    BOOST_CHECK(!same.value().changed);
    BOOST_CHECK(same.value().current.tag == latest.tag);
    auto next = QuotaDefaults::from(amount(0, 1), amount(0, 1)).value();
    auto overflow = planQuotaDefaultsChange(row, latest.tag, next);
    BOOST_REQUIRE(!overflow);
    BOOST_CHECK(overflow.error().code == ErrorCode::IntegrityError);
}

// 快照独立保存全部十三项加载值，不裁剪也不借用输入。
BOOST_AUTO_TEST_CASE(snapshot_keeps_thirteen_loaded_values_without_clipping_or_borrowing) {
    static_assert(!std::is_default_constructible_v<InstanceTransferLimits>);
    TransferPolicySettings policy;
    policy.totalRates = { TransferRate{}, TransferRate::from(1048576).value() };
    policy.defaultRates.upload = TransferRate::from(1).value();
    policy.instanceMax = TransferCount::from(3).value();
    policy.instanceDownloads = TransferCount::from(4).value();
    policy.defaultUploads = TransferCount::from(15).value();
    policy.downloadsPerUser = TransferCount::from(16).value();
    UploadSettings uploads;
    uploads.capacity = { UserActiveLimit::from(100000).value(), InstanceActiveLimit{}, UploadRecordLimit::from(2147483647).value(), UploadRecordLimit{} };
    uploads.time = { UploadDays::from(1).value(), UploadDays::from(3650).value(), UploadDays::from(90).value() };
    const auto view = InstanceTransferLimits::from(policy, uploads).value();
    policy = {};
    uploads = {};
    BOOST_CHECK_EQUAL(view.totalRates().upload.value(), 0);
    BOOST_CHECK_EQUAL(view.totalRates().download.value(), 1048576);
    BOOST_CHECK_EQUAL(view.instanceUploads().value(), 3);
    BOOST_CHECK_EQUAL(view.instanceDownloads().value(), 4);
    BOOST_CHECK_EQUAL(view.defaultUploads().value(), 15);
    BOOST_CHECK_EQUAL(view.defaultDownloads().value(), 16);
    BOOST_CHECK_EQUAL(view.capacity().activeUser.value(), 100000);
    BOOST_CHECK_EQUAL(view.capacity().activeInstance.value(), 0);
    BOOST_CHECK_EQUAL(view.capacity().recordsUser.value(), 2147483647);
    BOOST_CHECK_EQUAL(view.capacity().recordsInstance.value(), 0);
    BOOST_CHECK_EQUAL(view.time().idle.value(), 1);
    BOOST_CHECK_EQUAL(view.time().lifetime.value(), 3650);
    BOOST_CHECK_EQUAL(view.time().retention.value(), 90);
    uploads.time.idle = uploads.time.lifetime;
    BOOST_CHECK(InstanceTransferLimits::from(policy, uploads));
    uploads.time.idle = uploads.time.lifetime.add(1).value();
    BOOST_CHECK(!InstanceTransferLimits::from(policy, uploads));
}

// 调度保留类型化条件、上下文和拒绝原因。
BOOST_AUTO_TEST_CASE(dispatcher_preserves_typed_condition_context_and_rejection) {
    AdminResourceDispatcherFixture fixture;
    AdminResourceDispatcher& dispatcher = fixture;
    RequestContext ctx{ { SessionDigest({}), CredentialMode::Cookie }, RequestId::parse("00000000-0000-4000-8000-000000000004").value() };
    const auto view = quotaDefaultsView(settings()).value();
    fixture.getQuotaDefaults = [](auto, auto, auto) { return SubmitError::Stopping; };
    fixture.getInstanceTransferLimits = [](auto, auto, auto) { return SubmitError::QueueFull; };
    fixture.setQuotaDefaults = [&](RequestContext actual, SetQuotaDefaults command, auto) {
        BOOST_CHECK(actual.requestId == ctx.requestId);
        BOOST_CHECK(actual.credential.mode == CredentialMode::Cookie);
        BOOST_CHECK(command.expected == view.tag);
        BOOST_CHECK(command.value == view.value);
        return SubmitError::InternalError;
    };
    BOOST_CHECK(std::get<SubmitError>(dispatcher.submit(ctx, GetQuotaDefaults{}, {})) == SubmitError::Stopping);
    BOOST_CHECK(std::get<SubmitError>(dispatcher.submit(ctx, SetQuotaDefaults{ view.tag, view.value }, {})) == SubmitError::InternalError);
    BOOST_CHECK(std::get<SubmitError>(dispatcher.submit(ctx, GetInstanceTransferLimits{}, {})) == SubmitError::QueueFull);
}
}  // namespace
}  // namespace anof::testing
