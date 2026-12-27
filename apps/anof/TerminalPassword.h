// 提供初始化和重置管理员密码的交互式输入入口。

#pragma once
#include <anof/domain/identity/Secrets.h>

#include <variant>

namespace anof::app {
/// 从控制终端读取并核对新密码。
/// 仅从自有 /dev/tty 读取两次，无 argv/env/stdin 密码入口；中断时恢复终端设置。
Result<PasswordInput> readConfirmedPassword();

/// 区分终端不可用、输入错误、读取中断和设备错误。
enum class TerminalError { Unavailable,
                           InvalidInput,
                           Interrupted,
                           IoError };

/// 携带成功输入或可映射为本地退出码的终端错误。
template <class T>
using TerminalResult = std::variant<T, TerminalError>;

/// 为管理员重置读取确认密码，保留中断和终端故障的区别。
TerminalResult<PasswordInput> readResetPassword();
}  // namespace anof::app
