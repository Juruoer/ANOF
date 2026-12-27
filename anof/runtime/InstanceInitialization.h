// 提供离线初始化及启动前取得实例使用权的入口。

#pragma once
#include <anof/application/maintenance/PrepareInstance.h>
#include <anof/application/maintenance/TransferInitialization.h>

namespace anof::runtime {
/// 离线同步装配；不创建 EventLoop、HTTP、Session 或在线密码 worker。
InitResult<InitReceipt> initializeInstance(TransferInitOptions options, PasswordInput password);

/// 打开待完成的初始化现场，核验既有引导结果后继续发布。
InitResult<InitReceipt> finishInitialization(const std::filesystem::path& root);

/// 取得实例锁并核对配置、持久格式和内容绑定，成功后移交使用权。
Result<PreparedInstance> prepareContentInstance(const std::filesystem::path&);
}  // namespace anof::runtime
