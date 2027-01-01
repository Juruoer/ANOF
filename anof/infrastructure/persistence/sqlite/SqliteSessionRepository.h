// 提供按用户和摘要管理会话的事务访问。

#pragma once

#include <anof/application/ports/SessionManagementRepository.h>
#include <anof/application/ports/SessionRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransactionContext.h>

namespace anof::infrastructure::sqlite {
/// 在所属事务内登记会话、统计有效会话或撤销访问。
/// 写入时保留令牌摘要和授权证据，调用方负责提交相关账户变更与审计。
class SqliteSessionRepository final : public SessionRepository, public SessionManagementRepository {
public:
    explicit SqliteSessionRepository(SqliteTransactionContext& context) : context_(context) {}
    /// 按给定时刻统计仍有效的账户会话。
    Result<SessionCount> countActive(UserId, UtcTime) override;
    /// 复核当前凭据并列出本人全部有效登录，超出硬上限时拒绝返回部分数据。
    Result<std::vector<ActiveSession>> listActive(UserId, const SessionCredential&, UtcTime) override;
    /// 只允许撤销本人的其他有效登录，跨账户目标与不存在的目标均返回 NotFound。
    Result<void> revokeOther(UserId, const SessionCredential&, SessionId, UtcTime) override;
    /// 保留当前会话并返回同一事务内实际撤销的其他有效登录数。
    Result<SessionCount> revokeOthers(UserId, const SessionCredential&, UtcTime) override;
    /// 只保存会话摘要及授权证据，不保存原始令牌。
    Result<void> insert(const NewSession&) override;
    /// 撤销与凭据和账户匹配的会话，返回本次是否实际撤销。
    Result<bool> revoke(const SessionCredential&, UserId, UtcTime) override;
    /// 撤销该账户尚未撤销的会话，返回变化数量。
    Result<SessionCount> revokeAll(UserId, UtcTime) override;
    /// 分批删除已撤销、过期或授权代次失效的会话。
    Result<SessionCount> eraseInactive(UtcTime, PageSize) override;

private:
    SqliteTransactionContext& context_;
};
}  // namespace anof::infrastructure::sqlite
