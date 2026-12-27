// 为集成测试创建能被真实注册流程兑换的邀请。

#pragma once

#include <anof/application/identity/IdentityService.h>
#include <anof/runtime/InstanceIdentity.h>
#include <tests/integration/InitializedInstance.h>

namespace anof::testing {
/// 签发可用于注册的测试邀请，调用方负责保存可兑换的凭据。
inline Result<CreatedInvite> issueTestInvite(const InstanceLease& lease, const RequestContext& context) {
    auto resources = runtime::makeInstanceMetadataResources(lease);
    if (!resources) return resources.error();
    auto& r = resources.value();
    IdentityService service(*r.metadata, *r.clock, *r.identity->ids, *r.identity->issuer, *r.identity->invites,
                            r.identity->protection.get());
    return service.execute(context, CreateInviteCommand{ InviteUseLimit::from(1).value(),
                                                         InviteLifetimeSeconds::from(3600).value() });
}

/// 签发可用于注册的测试邀请，调用方负责保存可兑换的凭据。
inline Result<CreatedInvite> issueTestInvite(const std::filesystem::path& root, const RequestContext& context) {
    auto lease = acquireTestLease(root);
    if (!lease) return lease.error();
    return issueTestInvite(*lease.value(), context);
}
}  // namespace anof::testing
