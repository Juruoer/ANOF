// 提供邀请使用次数、加密历史和访问审计的事务入口。

#pragma once
#include <anof/application/ports/HistoryDeletion.h>
#include <anof/application/ports/InviteHistoryRepository.h>
#include <anof/application/ports/InviteRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransactionContext.h>

namespace anof::infrastructure::sqlite {
/// 在同一事务中登记、查询、消费或撤销邀请。
/// 查询资料不解封凭据，凭据访问另行记录审计。仓储只在所属事务内有效。
class SqliteInviteRepository final : public InviteRepository, public InviteHistoryRepository, public InviteDeletionRepository {
public:
    /// 删除邀请及回看材料，同时记录一次管理员删除事件。
    Result<void> deleteInvite(UserId, InviteId, RequestId, UtcTime) override;
    explicit SqliteInviteRepository(SqliteTransactionContext& context) : context_(context) {}
    /// 只读取邀请资料，不返回凭据密文。
    Result<std::optional<InviteInfo>> find(InviteId) override;
    /// 登记邀请及其凭据证据，交由外层事务提交。
    Result<void> insert(const NewInvite&) override;
    /// 按摘要条件消费一次，过期、撤销或次数耗尽均不能继续。
    Result<InviteInfo> consume(const InviteDigest&, UtcTime) override;
    /// 按身份撤销，结果区分本次变更与已无需变更。
    Result<bool> revoke(InviteId, UtcTime) override;

    /// 读取实例已登记的邀请密钥标识。
    Result<InviteKeyId> inviteKeyId() override;
    /// 读取邀请资料和加密凭据供授权后的历史访问。
    Result<std::optional<InviteHistoryRecord>> history(InviteId) override;
    /// 只记录凭据访问事件，不写出令牌。
    Result<void> appendAccess(const InviteAccessEvent&) override;

private:
    SqliteTransactionContext& context_;
};
}  // namespace anof::infrastructure::sqlite
