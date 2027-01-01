// 验证认证预算补充、来源归一化和限流表容量边界。

#define BOOST_TEST_MODULE AuthenticationLimiter
#include <anof/runtime/AuthenticationLimiter.h>
#include <anof/runtime/internal/FailedLoginWindow.h>

#include <boost/test/unit_test.hpp>
using namespace anof;
using namespace anof::runtime;

// 单调时间推进后，来源、登录名组合及全局预算应各自按速率恢复。
BOOST_AUTO_TEST_CASE(pair_source_and_global_budgets_use_monotonic_refill) {
    AuthenticationLimiter limiter;
    const auto now = AuthenticationLimiter::Time{};
    const auto a = AuthenticationSource::ipv4({ 127, 0, 0, 1 });
    const auto b = AuthenticationSource::ipv4({ 127, 0, 0, 2 });
    const auto login = LoginName::parse("member").value();
    for (int i = 0; i < 3; ++i) BOOST_CHECK(limiter.allow(a, login, now));
    BOOST_CHECK(!limiter.allow(a, login, now));
    BOOST_CHECK(limiter.allow(b, login, now));
    BOOST_CHECK(limiter.allow(a, LoginName::parse("second").value(), now));
    BOOST_CHECK(limiter.allow(a, LoginName::parse("third").value(), now));
    BOOST_CHECK(!limiter.allow(a, LoginName::parse("fourth").value(), now));
    BOOST_CHECK(limiter.allow(a, login, now + std::chrono::seconds(12)));
    BOOST_CHECK(!limiter.allow(a, login, now));
    for (unsigned char i = 3; i < 12; ++i) BOOST_CHECK(limiter.allow(AuthenticationSource::ipv4({ 127, 0, 0, i }), login, now));
    // 全局初始16次，加12秒补充6次；上面时钟倒退被夹紧，不额外补充。
    AuthenticationLimiter global;
    for (unsigned char i = 1; i <= 16; ++i) BOOST_CHECK(global.allow(AuthenticationSource::ipv4({ 10, 0, 0, i }), login, now));
    BOOST_CHECK(!global.allow(AuthenticationSource::ipv4({ 10, 0, 0, 17 }), login, now));
}

// 限流表满时拒绝新键，等价的 IPv4 地址不能绕过同一份预算。
BOOST_AUTO_TEST_CASE(bounded_entries_fail_closed_and_ipv4_has_one_representation) {
    AuthenticationLimiter limiter(2);
    auto now = AuthenticationLimiter::Time{};
    const auto a = AuthenticationSource::ipv4({ 127, 0, 0, 1 });
    const auto b = AuthenticationSource::ipv4({ 127, 0, 0, 2 });
    const auto login = LoginName::parse("member").value();
    BOOST_CHECK(limiter.allow(a, login, now));
    BOOST_CHECK(!limiter.allow(b, login, now));
    BOOST_CHECK(limiter.allow(b, login, now + std::chrono::minutes(10)));
    BOOST_CHECK(a == AuthenticationSource::ipv6({ 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 255, 255, 127, 0, 0, 1 }));
}

// 受理时按单调时间登记，写入失败也不会退还同账户同地址的窗口。
BOOST_AUTO_TEST_CASE(sample_windows_and_pending_limit_are_independent) {
    internal::FailedLoginWindow window;
    auto user = UserId::parse("00000000-0000-4000-8000-000000000002").value();
    auto now = internal::FailedLoginWindow::Time{};
    auto ip = AuthenticationSource::ipv4({ 192, 0, 2, 0 });
    auto yes = [] { return true; };
    BOOST_CHECK(!window.admit(user, ip, now, [] { return false; }));
    for (int n = 0; n < 32; ++n) {
        auto address = AuthenticationSource::ipv4({ 192, 0, 2, static_cast<std::uint8_t>(n) });
        if (n && n % 8 == 0) {
            BOOST_CHECK(!window.admit(user, address, now + std::chrono::milliseconds(999), yes));
            now += std::chrono::seconds(1);
        }
        BOOST_REQUIRE(window.admit(user, address, now, yes));
    }
    BOOST_CHECK(!window.admit(user, AuthenticationSource::ipv6({}), now + std::chrono::seconds(2), yes));
    for (int i = 0; i < 32; ++i) window.complete();
    BOOST_CHECK(window.idle());
    BOOST_CHECK(!window.admit(user, AuthenticationSource::ipv6(ip.bytes()), now + std::chrono::seconds(56), yes));
    BOOST_CHECK(window.admit(user, ip, now + std::chrono::seconds(57), yes));
    window.complete();
}
