// 签发新的会话或邀请凭据，同时返回供持久化匹配的摘要。

#pragma once

#include <anof/domain/identity/Session.h>

namespace anof {
/// 同时生成可交付的明文与可持久化的检索摘要。
class CredentialIssuer {
public:
    virtual ~CredentialIssuer() = default;

    /// 独立安全随机值，返回明文自有秘密及摘要；不得在 selector 调用。
    virtual Result<IssuedSessionToken> issueSession() = 0;

    /// 生成邀请码及其摘要，保护明文后才能持久化回看数据。
    virtual Result<IssuedInviteToken> issueInvite() = 0;
};
}  // namespace anof
