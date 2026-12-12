#define BOOST_TEST_MODULE AnofTransferSettings
#include <tests/support/TransferCapacityDispatcherFixture.h>
#include <anof/application/ports/InstancePreparation.h>
#include <anof/application/maintenance/PrepareInstance.h>

#include <boost/test/unit_test.hpp>

using namespace anof;

BOOST_AUTO_TEST_CASE(configuration_bounds_and_effective_upload_concurrency) {
    const InstanceConfiguration configuration;
    const auto& policy = configuration.transferPolicy;
    BOOST_CHECK_EQUAL(policy.instanceMax.value(), 5);
    BOOST_CHECK_EQUAL(policy.defaultUploads.value(), 2);
    BOOST_CHECK_EQUAL(policy.downloadsPerUser.value(), 2);
    BOOST_CHECK(!TransferCount::from(0));
    BOOST_CHECK(TransferCount::from(16));
    BOOST_CHECK(!TransferCount::from(17));
    auto requested = TransferCount::from(10).value();
    BOOST_CHECK_EQUAL(resolveAdmission(policy, requested, {}, {}).uploads.value(), 5);
}

BOOST_AUTO_TEST_CASE(rate_inheritance_is_per_direction_and_zero_is_explicit) {
    TransferPolicySettings settings;
    settings.defaultRates = { TransferRate::from(100).value(), TransferRate::from(200).value() };
    TransferRateOverrides online{ {}, TransferRate::from(25).value() };
    TransferRateOverrides user{ TransferRate{}, {} };
    auto rates = resolveAdmission(settings, {}, online, user).rates;
    BOOST_CHECK_EQUAL(rates.upload.value(), 0);
    BOOST_CHECK_EQUAL(rates.download.value(), 25);
    BOOST_CHECK_EQUAL(resolveAdmission(settings, {}, online, {}).rates.upload.value(), 100);
    BOOST_CHECK(!TransferRate::from(-1));
    BOOST_CHECK(TransferRate::from(1048576));
    BOOST_CHECK(!TransferRate::from(1048577));
}

BOOST_AUTO_TEST_CASE(upload_capacity_and_time_configuration) {
    InstanceConfiguration config;
    config.developmentHttp = true;
    const auto& limits = config.uploads.capacity;
    BOOST_CHECK_EQUAL(limits.activeUser.value(), 128);
    BOOST_CHECK_EQUAL(limits.activeInstance.value(), 0);
    BOOST_CHECK_EQUAL(limits.recordsUser.value(), 0);
    BOOST_CHECK_EQUAL(limits.recordsInstance.value(), 0);
    BOOST_CHECK_EQUAL(config.uploads.scanBatch.value(), 64);
    BOOST_CHECK_EQUAL(config.uploads.pruneBatch.value(), 100);
    BOOST_CHECK(validateInstanceConfiguration(config));
    config.uploads.time.lifetime = UploadDays::from(6).value();
    BOOST_CHECK(!validateInstanceConfiguration(config));
    BOOST_CHECK(!UserActiveLimit::from(0));
    BOOST_CHECK(!InstanceActiveLimit::from(100001));
    BOOST_CHECK(!UploadRecordLimit::from(2147483648LL));
    BOOST_CHECK(!UploadDays::from(3651));
}
BOOST_AUTO_TEST_CASE(direction_limits_and_instance_bandwidth_are_independent) {
    TransferPolicySettings policy;
    policy.instanceMax = TransferCount::from(5).value();
    policy.instanceDownloads = TransferCount::from(3).value();
    policy.totalRates.download = TransferRate::from(1024).value();
    const auto requested = TransferCount::from(8).value();
    const auto admission = resolveAdmission(policy, requested, {}, {}, requested);
    BOOST_CHECK_EQUAL(admission.uploads.value(), 5);
    BOOST_CHECK_EQUAL(admission.downloads.value(), 3);
    BOOST_CHECK_EQUAL(admission.rates.download.value(), 0);
    BOOST_CHECK_EQUAL(policy.totalRates.upload.value(), 0);
}

BOOST_AUTO_TEST_CASE(capacity_dispatcher_keeps_self_and_admin_targets_distinct) {
    testing::TransferCapacityDispatcherFixture fixture;
    fixture.getMyUploadCapacity = [](auto, auto, auto) { return SubmitError::QueueFull; };
    fixture.getDownloadConcurrency = [](auto, auto cmd, auto) {
        return cmd.target ? SubmitError::Stopping : SubmitError::QueueFull;
    };
    TransferCapacityDispatcher& dispatcher = fixture;
    auto id = UserId::parse("00000000-0000-4000-8000-000000000001").value();
    RequestContext ctx{ { SessionDigest({}), CredentialMode::Bearer }, RequestId::parse(id.toString()).value() };
    BOOST_CHECK(std::get<SubmitError>(dispatcher.submit(ctx, GetMyUploadCapacity{}, {})) == SubmitError::QueueFull);
    BOOST_CHECK(std::get<SubmitError>(dispatcher.submit(ctx, GetDownloadConcurrency{}, {})) == SubmitError::QueueFull);
    BOOST_CHECK(std::get<SubmitError>(dispatcher.submit(ctx, GetDownloadConcurrency{ id }, {})) == SubmitError::Stopping);
}
