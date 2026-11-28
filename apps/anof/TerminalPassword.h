#pragma once
#include <anof/domain/identity/Secrets.h>

#include <variant>

namespace anof::app {
// 仅从自有 /dev/tty 读取两次，无 argv/env/stdin 密码入口；中断时恢复终端设置。
Result<PasswordInput> readConfirmedPassword();
enum class TerminalError { Unavailable,
                           InvalidInput,
                           Interrupted,
                           IoError };
template <class T>
using TerminalResult = std::variant<T, TerminalError>;
TerminalResult<PasswordInput> readResetPassword();
}  // namespace anof::app
