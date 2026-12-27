// 封装密码、会话令牌和邀请码的敏感缓冲区，限制复制及输入形式。

#pragma once

#include <anof/core/Result.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>

namespace anof {
namespace detail {
/// 独立堆缓冲避免 std::string 的 SSO 移动留下本对象无法管理的副本。
/// 只保证自身持有的字节清零，不承诺擦除调用者、寄存器或分页副本。
/// view() 只借用当前缓冲区。跨异步阶段保留秘密时移动持有者，不能只保存视图。
class SecretStorage {
public:
    explicit SecretStorage(std::string_view text);
    ~SecretStorage();
    SecretStorage(SecretStorage&& other) noexcept;
    SecretStorage& operator=(SecretStorage&& other) noexcept;
    SecretStorage(const SecretStorage&) = delete;
    SecretStorage& operator=(const SecretStorage&) = delete;

    /// 借用当前持有的敏感文本，移动或销毁持有者后不得继续使用视图。
    std::string_view view() const noexcept { return size_ ? std::string_view(bytes_.get(), size_) : std::string_view{}; }

private:
    /// 擦除当前对象拥有的缓冲区，外部副本不受影响。
    void clear() noexcept;
    std::unique_ptr<char[]> bytes_;
    std::size_t size_ = 0;
};
}  // namespace detail

inline constexpr std::size_t kMinPasswordBytes = 8;
inline constexpr std::size_t kMaxPasswordBytes = 64;
inline constexpr std::string_view kPasswordSymbols = ".:@$!%*#_-~?&^";

/// 已通过输入规则的密码明文，只在验密或生成摘要期间借用。
class PasswordInput {
public:
    /// 按密码长度与允许字符集校验输入，调用者仍须自行处理原始缓冲区。
    static Result<PasswordInput> parse(std::string_view text);
    PasswordInput(PasswordInput&&) noexcept = default;
    PasswordInput& operator=(PasswordInput&&) noexcept = default;

    /// 借用当前持有的敏感文本，移动或销毁持有者后不得继续使用视图。
    std::string_view view() const noexcept { return value_.view(); }

private:
    explicit PasswordInput(std::string_view text) : value_(text) {}
    detail::SecretStorage value_;
};

/// 承载新签发的凭据明文，只能移动，不能记入日志。
class SecretToken {
public:
    /// 按会话令牌格式构造可移交的秘密文本。
    static Result<SecretToken> session(std::string_view text);

    /// 按邀请码格式构造可移交的秘密文本。
    static Result<SecretToken> invite(std::string_view text);
    SecretToken(SecretToken&&) noexcept = default;
    SecretToken& operator=(SecretToken&&) noexcept = default;

    /// 借用当前持有的敏感文本，移动或销毁持有者后不得继续使用视图。
    std::string_view view() const noexcept { return value_.view(); }

private:
    explicit SecretToken(std::string_view text) : value_(text) {}
    detail::SecretStorage value_;
};

/// 待兑换的邀请码文本，格式合法并不表示邀请仍然有效。
class InviteTokenText {
public:
    /// 检查邀请码格式并保存自有副本，是否可兑换由注册事务判定。
    static Result<InviteTokenText> parse(std::string_view text);
    InviteTokenText(InviteTokenText&&) noexcept = default;
    InviteTokenText& operator=(InviteTokenText&&) noexcept = default;

    /// 借用当前持有的敏感文本，移动或销毁持有者后不得继续使用视图。
    std::string_view view() const noexcept { return value_.view(); }

private:
    explicit InviteTokenText(std::string_view text) : value_(text) {}
    detail::SecretStorage value_;
};

/// 限制解析出的口令哈希成本，防止异常记录触发过量计算。
struct PasswordHashLimits {
    std::uint32_t maxMemoryKiB;
    std::uint32_t maxIterations;
    std::uint32_t maxParallelism;
};

/// 从编码串解析出的内存、迭代和并行参数。
struct PasswordHashParameters {
    std::uint32_t memoryKiB;
    std::uint32_t iterations;
    std::uint32_t parallelism;
};

/// 已核对格式与资源上限的编码密码摘要，验证时仍需提供密码。
class EncodedPasswordHash {
public:
    /// 仅检查有界 Argon2id PHC 结构与参数；真正密码验证由 crypto 适配器负责。
    /// limits 必须由已选定的密码预算提供，没有隐藏的无限上限。
    static Result<EncodedPasswordHash> parse(std::string_view text, PasswordHashLimits limits);
    EncodedPasswordHash(EncodedPasswordHash&&) noexcept = default;
    EncodedPasswordHash& operator=(EncodedPasswordHash&&) noexcept = default;

    /// 借用当前持有的敏感文本，移动或销毁持有者后不得继续使用视图。
    std::string_view view() const noexcept { return value_.view(); }
    PasswordHashParameters parameters() const noexcept { return parameters_; }

private:
    EncodedPasswordHash(std::string_view text, PasswordHashParameters parameters) : value_(text), parameters_(parameters) {}
    detail::SecretStorage value_;
    PasswordHashParameters parameters_;
};
}  // namespace anof
