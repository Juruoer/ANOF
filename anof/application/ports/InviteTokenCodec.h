// 将邀请码转换为查询邀请记录所用的摘要。

#pragma once

#include <anof/domain/identity/IdentityValues.h>
#include <anof/domain/identity/Secrets.h>

namespace anof {
/// 将收到的邀请码转换为可与持久记录比较的摘要。
class InviteTokenCodec {
public:
    virtual ~InviteTokenCodec() = default;

    /// 计算邀请查找键，能得到摘要不代表邀请可用。
    virtual Result<InviteDigest> digest(const InviteTokenText&) = 0;
};
}  // namespace anof
