#pragma once

#include <anof/application/ports/InstanceInitialization.h>
#include <anof/application/ports/OfflineInstanceAccess.h>
#include <anof/domain/identity/InviteHistory.h>
#include <anof/domain/identity/Secrets.h>

namespace anof {
// Bound to one instance at load. No filesystem I/O in seal/open. Verify digest on both paths.
class InviteProtection {
public:
    virtual ~InviteProtection() = default;
    virtual InstanceId instance() const noexcept = 0;
    virtual InviteKeyId keyId() const noexcept = 0;
    virtual Result<SealedInvite> seal(InviteId, const SecretToken&, const InviteDigest&) const = 0;
    virtual Result<SecretToken> open(InviteId, const SealedInvite&, const InviteDigest&) const = 0;
};

class InviteKeyStore {
public:
    virtual ~InviteKeyStore() = default;
    // Only for a fresh pending instance before bootstrap. Never create on finish or load.
    virtual InitResult<InviteKeyId> create(const InitializationLease&) = 0;
    virtual Result<std::unique_ptr<InviteProtection>> load(const InstanceLease&, InstanceId) = 0;
    // New restore staging only, before the restored database is finalized.
    virtual MaintenanceResult<InviteKeyId> createForRestore(const MaintenanceContext&,
                                                            const MaintenanceDestination&, InstanceId) = 0;
};
}  // namespace anof
