// 提供按注销状态读取任务列表的独立快照。

#pragma once

#include <anof/application/ports/AccountDeletionStore.h>
#include <anof/domain/identity/DeletionListing.h>

namespace anof {
/// 指定注销列表的过滤条件、页大小和续读起点。
struct DeletionListing {
    Principal actor;
    std::optional<DeletionState> state;
    PageSize size;
    std::optional<DeletionPosition> after;
    QueryBudget budget;
};

/// 授权与分页共享快照。未授权返回 Forbidden，超预算返回 QueryLimitExceeded。
class DeletionListingSnapshot : public AccountDeletionReadSnapshot {
public:
    /// 分页读取注销任务，下一页沿用当前状态过滤条件。
    virtual Result<DeletionListPage> listDeletions(const DeletionListing&) = 0;
};

/// 为管理员读取注销进度提供独立快照入口。
class DeletionListingStore : public AccountDeletionStore {
public:
    /// 取得注销列表及授权检查共用的快照。
    virtual Result<std::unique_ptr<DeletionListingSnapshot>> beginDeletionListingRead() = 0;
};
}  // namespace anof
