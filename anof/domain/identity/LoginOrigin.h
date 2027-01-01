// 描述登录时核实的地址和仅供识别的客户端信息。
#pragma once
#include <anof/domain/identity/AuthenticationSource.h>
#include <anof/domain/identity/IdentityValues.h>

#include <chrono>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace anof {
/// 名称按 UTF-8 字节计长，自有存储可跨过请求体和异步验密的生命周期。
class ClientName {
public:
    /// 与显示名称共用字符检查，超长或含控制字符直接拒绝。
    static Result<ClientName> parse(std::string_view input) {
        if (input.size() > 64 || !DisplayName::parse(input)) return ErrorCode::InvalidArgument;
        return ClientName(input);
    }
    const std::string& value() const noexcept { return text_; }

private:
    explicit ClientName(std::string_view input) : text_(input) {}
    std::string text_;
};

/// 仅表示识别到的平台，未知时不保存原始标头。
enum class ClientPlatform { Android,
                            Ios,
                            Windows,
                            Macos,
                            Linux };

/// 名称和平台分别识别，均不能参与鉴权。
struct LoginClient {
    std::optional<ClientName> name;
    std::optional<ClientPlatform> platform;
};

/// 登录时的来源，后续访问、地址变化和退出都不更新它。
struct LoginOrigin {
    AuthenticationSource source;
    LoginClient client;
};

/// 身份执行器对失败采样的进程级上限，时间窗口按单调时钟计算。
inline constexpr std::size_t kFailedLoginKeys = 4096;
inline constexpr std::size_t kFailedLoginOutstanding = 32;
inline constexpr std::size_t kFailedLoginPerSecond = 8;
inline constexpr std::chrono::seconds kFailedLoginWindow{ 60 };
}  // namespace anof
