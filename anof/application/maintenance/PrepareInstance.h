// 声明启动配置校验与持锁的实例准备结果。

#pragma once

#include <anof/application/ports/ContentStore.h>

namespace anof {

/// 保存启动检查通过后的实例配置、内容保护能力和独占访问权，交给运行中的服务持有。
/// 按成员声明的逆序析构。先销毁可能持有密钥的保护对象，再释放实例锁。
struct PreparedInstance {
    std::unique_ptr<InstanceLease> lease;
    InstanceConfiguration configuration;
    std::unique_ptr<ContentProtection> protection{};
};

/// 检查实例的监听地址、访问模式和代理设置能否用于启动。
/// 监听地址须为回环地址。开发模式禁用浏览器身份，代理模式还要核对公开来源和受信代理。
Result<void> validateInstanceConfiguration(const InstanceConfiguration& configuration);

/// 取得实例锁并核验配置和数据库，成功时交给调用方继续持锁。
/// 此入口只接纳明文实例。需要加载内容绑定时使用 runtime 的 prepareContentInstance。
/// 先锁、再读取配置、最后校验元数据，任何失败均释放本次获得的锁。
/// 在启动 HTTP/worker 前调用，不在服务请求回调中执行阻塞维护操作。
Result<PreparedInstance> prepareInstance(const std::filesystem::path& root, InstanceLockProvider& locks,
                                         InstanceConfigurationLoader& configuration, InstanceMaintenance& maintenance);

}  // namespace anof
