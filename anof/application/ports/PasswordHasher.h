// 隔离密码哈希与验证工作，避免元数据用例直接依赖计算实现。

#pragma once

#include <anof/domain/identity/Secrets.h>

namespace anof {
/// 执行阻塞的密码计算，调用者须先释放数据库事务。
class PasswordHasher {
public:
    virtual ~PasswordHasher() = default;

    /// 为新口令生成可持久化的密码哈希。
    /// 仅在线密码 worker 或离线维护调用线程使用。编码结构校验不等于密码已验证，执行前仍检查适配器预算。
    virtual Result<EncodedPasswordHash> hash(const PasswordInput&) = 0;

    /// 区分密码不匹配与计算失败，只有前者返回成功值 false。
    virtual Result<bool> verify(const PasswordInput&, const EncodedPasswordHash&) = 0;
};
}  // namespace anof
