#define BOOST_TEST_MODULE TransferRateBucket
#include <anof/runtime/TransferRateBucket.h>
#include <tests/support/EventLoopWait.h>
#include <boost/test/unit_test.hpp>

using namespace anof;
using namespace anof::runtime;
BOOST_AUTO_TEST_CASE(shared_credit_short_writes_round_robin_and_cancellation) {
    muduox::net::EventLoop loop;
    TransferByteAllowance::Clock::time_point now{};
    auto bucket = std::make_shared<TransferRateBucket>(loop, TransferRate::from(1).value(), [&] { return now; });
    RateStream a(bucket), b(bucket);
    now += std::chrono::seconds(5);
    BOOST_REQUIRE_EQUAL(a.acquire(10000, {}), 1024U);
    a.settle(1000);
    BOOST_REQUIRE_EQUAL(b.acquire(10000, {}), 24U);
    b.settle(24);
    bool first = false, second = false;
    BOOST_REQUIRE_EQUAL(a.acquire(64, [&] {
        auto bytes = a.acquire(64, {});
        BOOST_REQUIRE_EQUAL(bytes, 64U);
        a.settle(bytes);
        first = true;
    }), 0U);
    BOOST_REQUIRE_EQUAL(b.acquire(64, [&] {
        BOOST_CHECK(first);
        auto bytes = b.acquire(64, {});
        BOOST_REQUIRE_EQUAL(bytes, 64U);
        b.settle(bytes);
        second = true;
    }), 0U);
    now += std::chrono::milliseconds(125);
    BOOST_REQUIRE(test::waitFor(loop, [&] { return second; }));
    bool cancelledWake = false, resumed = false;
    BOOST_REQUIRE_EQUAL(a.acquire(1, [&] { cancelledWake = true; }), 0U);
    a.cancel();
    BOOST_REQUIRE_EQUAL(b.acquire(1, [&] { resumed = true; }), 0U);
    bucket->configure(TransferRate{});
    BOOST_REQUIRE(test::waitFor(loop, [&] { return resumed; }));
    BOOST_CHECK(!cancelledWake);
    BOOST_REQUIRE_EQUAL(b.acquire(65536, {}), 65536U);
    b.settle(100);
    bucket->configure(TransferRate::from(1).value());
    BOOST_CHECK_EQUAL(b.acquire(1, [] {}), 0U);
}
