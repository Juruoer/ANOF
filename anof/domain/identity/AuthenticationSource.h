// 将连接对端转换为统一的认证来源，供不同地址表示共享限流规则。

#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

namespace anof {
/// 可信入口从连接对端或经代理策略核实的唯一地址构造，不能采信客户端自报地址。
/// IPv4 统一为 IPv4-mapped IPv6，避免相同来源使用两种表示绕过限流。
class AuthenticationSource {
public:
    static AuthenticationSource ipv4(std::array<std::uint8_t, 4> bytes) {
        std::array<std::uint8_t, 16> value{};
        value[10] = 255;
        value[11] = 255;
        for (std::size_t i = 0; i < bytes.size(); ++i) value[i + 12] = bytes[i];
        return AuthenticationSource(value);
    }
    static AuthenticationSource ipv6(std::array<std::uint8_t, 16> bytes) { return AuthenticationSource(bytes); }
    /// 以网络字节序交给持久化和展示层。
    const std::array<std::uint8_t, 16>& bytes() const noexcept { return bytes_; }
    friend bool operator==(const AuthenticationSource& a, const AuthenticationSource& b) { return a.bytes_ == b.bytes_; }

private:
    explicit AuthenticationSource(std::array<std::uint8_t, 16> bytes) : bytes_(bytes) {}
    std::array<std::uint8_t, 16> bytes_;
};
}  // namespace anof
