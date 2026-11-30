#pragma once

#include <anof/application/ports/BrowseMetadataStore.h>
#include <anof/domain/identity/AccountDeletion.h>

namespace anof {
struct AcceptAccountDeletion {
    UserId target;
    Revision expectedUserRevision;
    UserId actor;
    RequestId request;
    UtcTime now;
};

class AccountDeletionReader {
public:
    virtual ~AccountDeletionReader() = default;
    // 未分配的 ID 才返回 nullopt；不能根据普通资料查询缺失推断已注销。
    virtual Result<std::optional<AccountLifecycle>> lifecycle(UserId) = 0;
    virtual Result<std::optional<AccountDeletionTask>> findTask(UserId) = 0;
    // 按目标 ID 严格 seek，包含受阻任务，排除已完成任务。
    virtual Result<Page<AccountDeletionTask, UserId>> unfinished(PageSize, std::optional<UserId> after) = 0;
    // 两个空间内所有非终态或仍有 cleanup_pending 的上传；按上传 ID seek。
    virtual Result<Page<Upload, UploadId>> transferResponsibilities(UserId, PageSize, std::optional<UploadId> after) = 0;
};

class AccountDeletionRepository : public AccountDeletionReader {
public:
    // 调用者在本写事务复核操作者会话、角色、密码快照和条件种类。
    // 仅在册普通目标且资料版本匹配；退出、撤销、唯一任务和受理审计一起写入。
    virtual Result<AccountDeletionTask> accept(const AcceptAccountDeletion&) = 0;

    // 以下写入检查任务版本、PROCESSING 状态与对应阶段；陈旧条件为 PreconditionFailed。
    // 每一批与其账本、结果删除证据及进度共享提交。事件时间不倒退。
    // 仅无持久传输责任和预留时推进；尚有责任返回 UploadBusy。文件/租约在事务外核实。
    virtual Result<AccountDeletionTask> finishTransfers(DeletionCondition, UtcTime) = 0;
    // 一棵合法私有回收站子树或至多 kTreeOperationLimit 个活动节点。仅余根且账目正确才进入 Finalize。
    virtual Result<AccountDeletionTask> purgePrivateBatch(DeletionCondition, UtcTime) = 0;
    // 删除最后的活动根及额度、保留历史 ID、释放登录名并记录唯一完成审计。
    virtual Result<AccountDeletionTask> finalize(DeletionCondition, UtcTime) = 0;
    // 保留阶段；block 仅用于 PROCESSING，resume 仅用于 BLOCKED，由调用者先复核文件责任。
    // resume 必须同时复核持久阶段前置条件；不能直接跳过损坏的批次。
    virtual Result<AccountDeletionTask> block(DeletionCondition, DeletionBlockReason, UtcTime) = 0;
    virtual Result<AccountDeletionTask> resume(DeletionCondition, UtcTime) = 0;
};

class AccountDeletionReadSnapshot : public BrowseReadSnapshot {
public:
    virtual AccountDeletionReader& deletions() = 0;
};
class AccountDeletionTransaction : public BrowseTransaction {
public:
    virtual AccountDeletionRepository& deletions() = 0;
};
// 同一连接的读写视图互斥。提交结果未知后使用新连接查询任务与资源责任。
class AccountDeletionStore : public BrowseMetadataStore {
public:
    virtual Result<std::unique_ptr<AccountDeletionReadSnapshot>> beginDeletionRead() = 0;
    virtual Result<std::unique_ptr<AccountDeletionTransaction>> beginDeletionWrite() = 0;
};
}  // namespace anof
