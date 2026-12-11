#pragma once

#include <anof/application/ports/DirectoryCopyRepository.h>
#include <anof/application/ports/DriveMetadataStore.h>
#include <anof/application/ports/TransferPolicyRepository.h>

namespace anof::testing {
// New isolated instance, valid administrator and member, two or more source nodes.
// Each connect() opens an independent store against the same fixture.
class TestTransferPolicyBackend {
public:
    virtual ~TestTransferPolicyBackend() = default;
    virtual std::unique_ptr<DriveMetadataStore> connect() = 0;
    virtual UserId member() const = 0;
    virtual PolicyChangeActor actor() const = 0;
    virtual DirectoryCopyPlan copyPlan() const = 0;
    virtual std::size_t copyAuditCount() = 0;
    virtual std::vector<TransferPolicyEvent> policyAudit() = 0;
    // Report StorageFull after the first destination node is inserted.
    virtual void failCopyAfterFirstInsert() = 0;
    // Commit durably, then report CommitOutcomeUnknown once on the next commit.
    virtual void loseNextCommitAcknowledgement() = 0;
};
std::unique_ptr<TestTransferPolicyBackend> makeTestTransferPolicyBackend();
}  // namespace anof::testing
