// 供授权回看使用，删除邀请时一并删除密文。

#pragma once

#include <anof/domain/identity/Invite.h>

namespace anof {
/// 标识用于保护邀请码的密钥，不能代替密钥本身。
struct InviteKeyId {
    std::array<std::uint8_t, 32> bytes;
};

/// 内部记录将邀请身份、摘要与密文绑定，不向列表查询暴露。
struct InviteHistoryRecord {
    InviteInfo info;
    InviteDigest digest;
    SealedInvite sealed;
};
}  // namespace anof
