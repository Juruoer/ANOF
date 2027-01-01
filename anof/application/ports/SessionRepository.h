// 在账户事务中管理活跃会话数量、登记、撤销和失效清理。

#pragma once

#include <anof/core/Page.h>
#include <anof/domain/identity/Session.h>

namespace anof {
/// 统计当前快照中的会话，时间判断采用调用者传入的时刻。
class SessionReader {
public:
    virtual ~SessionReader() = default;

    /// 仅计未撤销、未到期且 epoch 匹配的会话；调用方同事务检查上限并插入。
    /// 两种凭据模式合计；共用一个账户上限。
    virtual Result<SessionCount> countActive(UserId, UtcTime) = 0;
};

/// 在当前事务内管理会话的签发、撤销和过期清理。
class SessionRepository : public SessionReader {
public:
    /// 登记已签发会话，适配器分配独立的随机 SessionId，调用方在同一事务检查名额。
    virtual Result<void> insert(const NewSession&) = 0;

    /// 按凭据和账户撤销会话，返回是否实际改变记录。
    virtual Result<bool> revoke(const SessionCredential&, UserId, UtcTime) = 0;

    /// 撤销目标账户的会话并返回受影响数量。
    virtual Result<SessionCount> revokeAll(UserId, UtcTime) = 0;

    /// 最多 size 条，按 expires_at/digest 顺序删除撤销、到期或 epoch 失效项。
    virtual Result<SessionCount> eraseInactive(UtcTime, PageSize size) = 0;
};
}  // namespace anof
