// 封装临时实例的创建、持锁打开和测试资源获取。

#pragma once
#include <anof/infrastructure/system/LinuxInstanceLock.h>
#include <anof/runtime/InstanceInitialization.h>
#include <anof/runtime/InstancePasswordPolicy.h>

namespace anof::testing {
/// 取得独占实例租约，调用方负责保持租约直到所有借用结束。
inline Result<std::unique_ptr<InstanceLease>> acquireTestLease(const std::filesystem::path& root) {
    auto locks = infrastructure::system::makeLinuxInstanceLockProvider();
    if (!locks) return locks.error();
    return locks.value()->acquire(root);
}

/// 构造与测试实例资源相符的初始化参数。
inline TransferInitOptions testInitOptions(const std::filesystem::path& root) {
    const QuotaDelta quota{ ByteCount::from(1LL << 40).value(), NodeCount::from(100).value() };
    InstanceConfiguration config;
    config.developmentHttp = true;
    config.port = 0;
    config.metadataQueue = 1;
    config.shutdownGraceSeconds = 0.5;
    return { InitOptions{ root,
                          LoginName::parse("administrator").value(),
                          DisplayName::parse("Test administrator").value(),
                          { quota, quota, quota },
                          UserLimit::from(10).value(),
                          config },
             ByteCount::from(1048576).value() };
}

/// 通过实例初始化入口准备可供后续打开的数据。
inline InitResult<InitReceipt> initializeTestInstance(const std::filesystem::path& root) {
    // 仅测试输入；生产入口从终端读取，不提供这个密码或默认账户。
    return runtime::initializeInstance(testInitOptions(root), PasswordInput::parse("fixture-password-only").value());
}
}  // namespace anof::testing
