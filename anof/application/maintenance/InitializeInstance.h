// 分开提供首次初始化和继续发布已有实例的入口。

#pragma once
#include <anof/application/ports/ContentStore.h>
#include <anof/application/ports/IdentityIdGenerator.h>
#include <anof/application/ports/InstanceInitialization.h>
#include <anof/application/ports/PasswordHasher.h>

namespace anof {
/// 负责首次创建实例，已有待完成标记时应先核对上次结果。
class InitializeInstance {
public:
    InitializeInstance(InstanceInitializer& files, InstanceBootstrap& database, PasswordHasher& passwords,
                       IdentityIdGenerator& ids, Clock& clock, ContentKeyStore& keys)
        : files_(files), database_(database), passwords_(passwords), ids_(ids), clock_(clock), keys_(keys) {}

    /// 准备实例并引导数据库，完成后发布实例标记。
    InitResult<InitReceipt> execute(TransferInitOptions options, PasswordInput password, RequestId requestId);

private:
    InstanceInitializer& files_;
    InstanceBootstrap& database_;
    PasswordHasher& passwords_;
    IdentityIdGenerator& ids_;
    Clock& clock_;
    ContentKeyStore& keys_;
};

/// 处理引导事务之后尚未完成的实例发布，不重新设置管理员凭据。
class FinishInitialization {
public:
    FinishInitialization(InstanceInitializer& files, InstanceBootstrap& database) : files_(files), database_(database) {}

    /// 核验待完成的实例并继续发布，不能用于重建数据库。
    InitResult<InitReceipt> execute(const std::filesystem::path& root);

private:
    InstanceInitializer& files_;
    InstanceBootstrap& database_;
};
}  // namespace anof
