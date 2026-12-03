#pragma once

#include <anof/application/ports/AccountDeletionStore.h>
#include <anof/domain/identity/DeletionListing.h>

namespace anof {
struct DeletionListing {
    Principal actor;
    std::optional<DeletionState> state;
    PageSize size;
    std::optional<DeletionPosition> after;
    QueryBudget budget;
};
// 授权与分页共享快照。未授权返回 Forbidden，超预算返回 QueryLimitExceeded。
class DeletionListingSnapshot : public AccountDeletionReadSnapshot {
public:
    virtual Result<DeletionListPage> listDeletions(const DeletionListing&) = 0;
};
class DeletionListingStore : public AccountDeletionStore {
public:
    virtual Result<std::unique_ptr<DeletionListingSnapshot>> beginDeletionListingRead() = 0;
};
}  // namespace anof
