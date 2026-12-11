#define BOOST_TEST_MODULE AnofTransferSettings
#include <anof/application/ports/InstancePreparation.h>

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
