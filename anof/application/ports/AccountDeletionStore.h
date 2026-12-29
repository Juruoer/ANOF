// 在账户生命周期事务中记录注销任务、分批清理进度和阻塞原因。

#pragma once

#include <anof/application/ports/BrowseMetadataStore.h>
#include <anof/domain/identity/AccountDeletion.h>

namespace anof {
/// 绑定注销申请的操作者、目标和受理时需要复核的条件。
struct AcceptAccountDeletion {
    UserId target;
    Revision expectedUserRevision;
    UserId actor;
    RequestId request;
    UtcTime now;
};

/// 读取账户生命周期及未完成的清理责任。
class AccountDeletionReader {
public:
    virtual ~AccountDeletionReader() = default;

    /// 查询用户标识所处的账户生命周期阶段。
    /// 未分配的 ID 才返回 nullopt；不能根据普通资料查询缺失推断已注销。
    virtual Result<std::optional<AccountLifecycle>> lifecycle(UserId) = 0;

    /// 按账户查找注销进度，查无任务与读取失败分开返回。
    virtual Result<std::optional<AccountDeletionTask>> findTask(UserId) = 0;

    /// 按目标 ID 严格 seek，包含受阻任务，排除已完成任务。
    virtual Result<Page<AccountDeletionTask, UserId>> unfinished(PageSize, std::optional<UserId> after) = 0;

    /// 两个空间内所有非终态或仍有 cleanup_pending 的上传；按上传 ID seek。
    virtual Result<Page<Upload, UploadId>> transferResponsibilities(UserId, PageSize, std::optional<UploadId> after) = 0;
};

/// 按阶段推进注销，每次状态变化都在当前事务中完成。
class AccountDeletionRepository : public AccountDeletionReader {
public:
    /// 受理账户注销并创建后续清理任务。
    /// 调用者在本写事务复核操作者会话、角色、密码快照和条件种类。
    /// 只接受资料版本匹配的在册普通用户。退出、撤销、唯一任务和受理审计一起写入。
    /// 所有活动分享须随受理失效，不等待后台清除私有空间。
    virtual Result<AccountDeletionTask> accept(const AcceptAccountDeletion&) = 0;

    /// 以下写入检查任务版本、PROCESSING 状态与对应阶段；陈旧条件为 PreconditionFailed。
    /// 每一批与其账本、结果删除证据及进度共享提交。事件时间不倒退。
    /// 仅无持久传输责任和预留时推进；尚有责任返回 UploadBusy。文件/租约在事务外核实。
    virtual Result<AccountDeletionTask> finishTransfers(DeletionCondition, UtcTime) = 0;

    /// 一棵合法私有回收站子树或至多 kTreeOperationLimit 个活动节点。仅余根且账目正确才进入 Finalize。
    virtual Result<AccountDeletionTask> purgePrivateBatch(DeletionCondition, UtcTime) = 0;

    /// 删除最后的活动根及额度、保留历史 ID、释放登录名并记录唯一完成审计。
    virtual Result<AccountDeletionTask> finalize(DeletionCondition, UtcTime) = 0;

    /// 保留阶段；block 仅用于 PROCESSING，resume 仅用于 BLOCKED，由调用者先复核文件责任。
    /// resume 必须同时复核持久阶段前置条件；不能直接跳过损坏的批次。
    virtual Result<AccountDeletionTask> block(DeletionCondition, DeletionBlockReason, UtcTime) = 0;

    /// 按预期条件恢复阻塞任务，保留发生阻塞时的处理阶段。
    virtual Result<AccountDeletionTask> resume(DeletionCondition, UtcTime) = 0;
};

/// 将注销状态与账户、浏览数据放在同一读快照中。
class AccountDeletionReadSnapshot : public BrowseReadSnapshot {
public:
    virtual AccountDeletionReader& deletions() = 0;
};

/// 允许在同一事务内受理注销和修改相关账户状态。
class AccountDeletionTransaction : public BrowseTransaction {
public:
    virtual AccountDeletionRepository& deletions() = 0;
};

/// 同一连接的读写视图互斥。提交结果未知后使用新连接查询任务与资源责任。
class AccountDeletionStore : public BrowseMetadataStore {
public:
    /// 取得一次一致的注销进度视图。
    virtual Result<std::unique_ptr<AccountDeletionReadSnapshot>> beginDeletionRead() = 0;

    /// 开启一个注销阶段使用的短事务，不跨越文件清理。
    virtual Result<std::unique_ptr<AccountDeletionTransaction>> beginDeletionWrite() = 0;
};
}  // namespace anof
