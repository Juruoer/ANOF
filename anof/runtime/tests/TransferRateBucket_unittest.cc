// 验证多用户多流之间的额度分配、短写结算和重新配置。

#define BOOST_TEST_MODULE TransferRateBucket
#include <anof/runtime/TransferRateBucket.h>
#include <tests/support/EventLoopWait.h>

#include <boost/test/unit_test.hpp>

using namespace anof;
using namespace anof::runtime;

// 多条流轮流消费共享额度，短写归还余额，取消移除等待。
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
    }),
                        0U);
    BOOST_REQUIRE_EQUAL(b.acquire(64, [&] {
        BOOST_CHECK(first);
        auto bytes = b.acquire(64, {});
        BOOST_REQUIRE_EQUAL(bytes, 64U);
        b.settle(bytes);
        second = true;
    }),
                        0U);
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

// 实例先轮转账户再轮转流，额度不足的账户不能阻塞其他用户。
BOOST_AUTO_TEST_CASE(instance_rotates_users_before_streams_and_skips_blocked_accounts) {
    muduox::net::EventLoop loop;
    TransferByteAllowance::Clock::time_point now{};
    auto clock = [&] { return now; };
    auto pool = std::make_shared<TransferRateBucket>(loop, TransferRate::from(1).value(), clock);
    auto a = std::make_shared<TransferRateBucket>(loop, TransferRate{}, clock, pool);
    auto b = std::make_shared<TransferRateBucket>(loop, TransferRate{}, clock, pool);
    RateStream a1(a), a2(a), a3(a), b1(b);
    std::string order;
    std::function<void(RateStream&, char)> queue = [&](RateStream& stream, char id) {
        auto grant = stream.acquire(1024, [&, id, target = &stream] {
            auto bytes = target->acquire(1024, {});
            BOOST_REQUIRE_EQUAL(bytes, 1024U);
            target->settle(bytes);
            order += id;
            if (id == 'b' && order.size() < 4) queue(*target, id);
            now += std::chrono::seconds(1);
        });
        BOOST_REQUIRE_EQUAL(grant, 0U);
    };
    queue(a1, '1');
    queue(a2, '2');
    queue(a3, '3');
    queue(b1, 'b');
    now += std::chrono::seconds(1);
    BOOST_REQUIRE(test::waitFor(loop, [&] { return order.size() == 5; }));
    BOOST_CHECK_EQUAL(order, "1b2b3");

    a->configure(TransferRate::from(1).value());
    bool skipped = false;
    BOOST_CHECK_EQUAL(a1.acquire(100, [] { BOOST_FAIL("blocked account woke"); }), 0U);
    BOOST_CHECK_EQUAL(b1.acquire(100, [&] {
        BOOST_REQUIRE_EQUAL(b1.acquire(100, {}), 100U);
        b1.settle(100);
        skipped = true;
    }),
                      0U);
    BOOST_REQUIRE(test::waitFor(loop, [&] { return skipped; }));
    a1.cancel();
}

// 两级额度在退款、改限和取消后保持一致，重连不能重置预算。
BOOST_AUTO_TEST_CASE(two_level_credit_refunds_reconfiguration_cancellation_and_reconnect) {
    muduox::net::EventLoop loop;
    TransferByteAllowance::Clock::time_point now{};
    auto clock = [&] { return now; };
    auto one = TransferRate::from(1).value();
    auto pool = std::make_shared<TransferRateBucket>(loop, one, clock);
    auto user = std::make_shared<TransferRateBucket>(loop, one, clock, pool);
    RateStream first(user), second(user);
    BOOST_CHECK_EQUAL(first.acquire(1, {}), 0U);
    now += std::chrono::seconds(10);
    BOOST_REQUIRE_EQUAL(first.acquire(800, {}), 800U);
    first.settle(300);
    BOOST_REQUIRE_EQUAL(second.acquire(4096, {}), 724U);
    second.cancel();
    second.cancel();
    BOOST_REQUIRE_EQUAL(first.acquire(4096, {}), 724U);
    first.settle(724);
    user->configure(TransferRate{});
    BOOST_CHECK_EQUAL(first.acquire(1, {}), 0U);
    auto fresh = std::make_shared<TransferRateBucket>(loop, one, clock, pool);
    RateStream reconnect(fresh);
    BOOST_CHECK_EQUAL(reconnect.acquire(1, {}), 0U);
    now += std::chrono::milliseconds(500);
    BOOST_REQUIRE_EQUAL(reconnect.acquire(4096, {}), 512U);
    reconnect.settle(512);
    BOOST_CHECK_EQUAL(first.acquire(1, {}), 0U);
    auto fast = std::make_shared<TransferRateBucket>(loop, TransferRate::from(1048576).value(), clock);
    RateStream burst(fast);
    now += std::chrono::seconds(1);
    BOOST_REQUIRE_EQUAL(burst.acquire(100000, {}), 65536U);
    burst.settle(65536);
    BOOST_CHECK_EQUAL(burst.acquire(1, {}), 0U);
}
