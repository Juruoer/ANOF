// 为账户、空间、邀请和实例引导生成用途独立的标识。

#pragma once

#include <anof/core/Id.h>

namespace anof {
/// 为账户、空间和初始化流程分配各自类型的标识。
class IdentityIdGenerator {
public:
    virtual ~IdentityIdGenerator() = default;
    virtual Result<UserId> nextUser() = 0;
    virtual Result<SpaceId> nextSpace() = 0;
    virtual Result<NodeId> nextNode() = 0;
    virtual Result<InviteId> nextInvite() = 0;
    virtual Result<InstanceId> nextInstance() = 0;
    virtual Result<OperationId> nextOperation() = 0;
};
}  // namespace anof
