#pragma once

#include <anof/application/identity/IdentityService.h>
#include <anof/runtime/InstanceIdentity.h>
#include <tests/integration/InitializedInstance.h>

namespace anof::testing {
// Offline tests must be able to acquire the same instance lock after seeding.
inline Result<CreatedInvite> issueTestInvite(const std::filesystem::path& root, const RequestContext& context) {
    auto lease = acquireTestLease(root);
    if (!lease) return lease.error();
    auto resources = runtime::makeInstanceMetadataResources(*lease.value());
    if (!resources) return resources.error();
    auto& r = resources.value();
    IdentityService service(*r.metadata, *r.clock, *r.identity->ids, *r.identity->issuer, *r.identity->invites,
                            r.identity->protection.get());
    return service.execute(context, CreateInviteCommand{ InviteUseLimit::from(1).value(),
                                                         InviteLifetimeSeconds::from(3600).value() });
}
}  // namespace anof::testing
