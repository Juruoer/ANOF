// 扩展同一元数据快照或事务中的 sessions()，只管理本人有效的账户登录。
#pragma once

#include <anof/domain/identity/Session.h>

#include <vector>

namespace anof {
/// 在鉴权所在的快照列出有效会话。返回自有数据，不向应用层交付其他会话的摘要。
class SessionManagementReader {
public:
    virtual ~SessionManagementReader() = default;

    /// 按创建时间降序、ID 升序返回全部有效行。凭据必须与本人唯一有效行匹配，否则拒绝。
    /// 超过 kSessionListLimit 视为数据异常，不能截断后谎报当前会话已失效。
    virtual Result<std::vector<ActiveSession>> listActive(UserId, const SessionCredential& current, UtcTime) = 0;
};

/// 撤销操作和身份审计共用调用方的写事务。先复核当前会话，再修改仍有效的其他行。
class SessionManagementRepository : public SessionManagementReader {
public:
    /// 指定自身返回 InvalidArgument。目标不存在、已失效或属于他人均返回 NotFound。
    virtual Result<void> revokeOther(UserId, const SessionCredential& current, SessionId target, UtcTime) = 0;

    /// 保留当前会话，返回实际撤销数。零表示无变化，应用层不追加审计。
    virtual Result<SessionCount> revokeOthers(UserId, const SessionCredential& current, UtcTime) = 0;
};
}  // namespace anof
