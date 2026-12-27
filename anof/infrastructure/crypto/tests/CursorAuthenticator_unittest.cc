// 核对游标认证域、载荷边界和独立密钥之间的隔离。

#define BOOST_TEST_MODULE AnofCursorAuthenticator
#include <anof/infrastructure/crypto/SodiumCursorAuthenticator.h>
#include <anof/infrastructure/crypto/internal/CursorAuthentication.h>
#include <sodium.h>

#include <boost/test/unit_test.hpp>

namespace anof::infrastructure::crypto {
// 修改载荷、标签或更换认证器均不能通过原签名。
BOOST_AUTO_TEST_CASE(round_trip_tampering_and_independent_instances) {
    auto a = makeSodiumCursorAuthenticator();
    auto b = makeSodiumCursorAuthenticator();
    BOOST_REQUIRE(a && b);
    const std::string payload = "{\"name\":\"文件\"}";
    auto tag = a.value()->sign(payload);
    BOOST_REQUIRE(tag);
    BOOST_TEST(a.value()->verify(payload, tag.value()).value());
    BOOST_TEST(!a.value()->verify(payload + " ", tag.value()).value());
    BOOST_TEST(!b.value()->verify(payload, tag.value()).value());
    for (auto& byte : tag.value()) {
        byte ^= 1;
        BOOST_TEST(!a.value()->verify(payload, tag.value()).value());
        byte ^= 1;
    }
}
// 认证域末尾的空字节和载荷内的零字节都必须参与计算。
BOOST_AUTO_TEST_CASE(exact_domain_includes_nul_and_raw_payload_bytes) {
    BOOST_REQUIRE(makeSodiumCursorAuthenticator());
    std::array<unsigned char, kCursorKeyBytes> key{};
    const std::string payload("a\0b", 3);
    auto tag = detail::authenticateCursor(key, payload);
    BOOST_REQUIRE(tag);
    std::string message("ANOF/listing-cursor/v2", sizeof("ANOF/listing-cursor/v2"));
    message += payload;
    CursorTag reference{};
    BOOST_REQUIRE_EQUAL(crypto_auth_hmacsha256(reference.data(),
                                               reinterpret_cast<const unsigned char*>(message.data()), message.size(), key.data()),
                        0);
    BOOST_TEST(tag.value() == reference, boost::test_tools::per_element());
    message.erase(sizeof("ANOF/listing-cursor/v2") - 1, 1);
    BOOST_REQUIRE_EQUAL(crypto_auth_hmacsha256(reference.data(),
                                               reinterpret_cast<const unsigned char*>(message.data()), message.size(), key.data()),
                        0);
    BOOST_TEST(tag.value() != reference);
}
// 签名与验证必须接受相同的长度范围。
BOOST_AUTO_TEST_CASE(payload_bounds_apply_to_sign_and_verify) {
    auto a = makeSodiumCursorAuthenticator();
    BOOST_REQUIRE(a);
    for (const auto size : { std::size_t(1), kListingCursorPayloadBytes }) {
        const std::string payload(size, 'x');
        auto tag = a.value()->sign(payload);
        BOOST_REQUIRE(tag);
        BOOST_TEST(a.value()->verify(payload, tag.value()).value());
    }
    for (const auto size : { std::size_t(0), kListingCursorPayloadBytes + 1 }) {
        const std::string payload(size, 'x');
        auto signedValue = a.value()->sign(payload);
        auto verified = a.value()->verify(payload, {});
        BOOST_REQUIRE(!signedValue && !verified);
        BOOST_CHECK(signedValue.error().code == ErrorCode::InvalidArgument);
        BOOST_CHECK(verified.error().code == ErrorCode::InvalidArgument);
    }
}
}  // namespace anof::infrastructure::crypto
