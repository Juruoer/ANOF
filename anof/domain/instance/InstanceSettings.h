// 保存实例人数上限与注册默认额度，使用同一设置版本协调修改。

#pragma once

#include <anof/core/Clock.h>
#include <anof/core/Id.h>
#include <anof/domain/drive/Quota.h>
#include <anof/domain/identity/IdentityValues.h>

namespace anof {
/// 持久化实例级运行设置，供账户创建与资源检查读取。
struct InstanceSettings {
    InstanceId instanceId;
    OperationId bootstrapOperationId;
    UtcTime initializedAt;
    UserLimit maxUsers;
    QuotaDelta defaultPrivate;
    QuotaDelta defaultContribution;
    Revision revision;
};
}  // namespace anof
