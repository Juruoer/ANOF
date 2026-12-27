// 为注销请求、后台批次和管理列表提供共享事务中的任务访问。

#pragma once
#include <anof/application/ports/DeletionListingStore.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransactionContext.h>

namespace anof::infrastructure::sqlite {
namespace detail {
/// 生成注销任务列表使用的查询文本，供执行和查询计划检查共用。
std::string deletionListingSql(bool filtered, bool after);
}  // namespace detail
/// 在借用的事务中查询或推进账户注销任务。
/// 受理后先结清上传责任，再分批清理私有树，最后释放登录名。每次推进都复核任务身份、阶段和版本。
/// 受阻记录保留原阶段，恢复前重查该阶段的责任和账目。
class SqliteAccountDeletionRepository final : public AccountDeletionRepository {
public:
    explicit SqliteAccountDeletionRepository(SqliteTransactionContext& context) : context_(context) {}
    /// 按管理列表条件读取任务，续页使用稳定排序键。
    Result<DeletionListPage> listDeletions(const DeletionListing&);
    /// 查询账户生命周期，避免将注销中的用户当作正常成员。
    Result<std::optional<AccountLifecycle>> lifecycle(UserId) override;
    /// 按原账户身份查任务，不依赖可复用的登录名。
    Result<std::optional<AccountDeletionTask>> findTask(UserId) override;
    /// 分批读取尚未完成的注销任务。
    Result<Page<AccountDeletionTask, UserId>> unfinished(PageSize, std::optional<UserId>) override;
    /// 汇总退出传输阶段前必须处理的上传责任。
    Result<Page<Upload, UploadId>> transferResponsibilities(UserId, PageSize, std::optional<UploadId>) override;
    /// 校验目标账户并持久化注销任务和账户状态变化。
    Result<AccountDeletionTask> accept(const AcceptAccountDeletion&) override;
    /// 区分未完成上传与预留失衡，满足条件后推进到私有树清理。
    Result<AccountDeletionTask> finishTransfers(DeletionCondition, UtcTime) override;
    /// 按批移除私有成员并同时结算引用和用量。
    Result<AccountDeletionTask> purgePrivateBatch(DeletionCondition, UtcTime) override;
    /// 仅在清理条件满足时释放登录名并完成任务。
    Result<AccountDeletionTask> finalize(DeletionCondition, UtcTime) override;
    /// 将任务标为受阻并记录原因。保留原阶段，允许在账目尚未修复时写入。
    Result<AccountDeletionTask> block(DeletionCondition, DeletionBlockReason, UtcTime) override;
    /// 重新核对相应阶段的证据后继续原任务。
    Result<AccountDeletionTask> resume(DeletionCondition, UtcTime) override;

private:
    /// 要求当前任务与命令匹配，恢复时改查受阻状态。
    Result<AccountDeletionTask> expected(DeletionCondition, bool blocked = false);
    /// 保存下一进度并推进版本，冲突时不能覆盖其他批次。
    Result<AccountDeletionTask> save(const AccountDeletionTask&, DeletionProgress, UtcTime);
    /// 检查是否仍有待处理上传或未结清的清理责任。
    Result<void> transfersClear(UserId);
    /// 核验最终注销前剩余的空间和传输责任。
    Result<void> finalizable(UserId);
    SqliteTransactionContext& context_;
};
}  // namespace anof::infrastructure::sqlite
