// 定义启动所需的排他租约、配置加载和维护检查接口。

#pragma once

#include <anof/core/Result.h>
#include <anof/domain/identity/PublicOrigin.h>
#include <anof/domain/identity/SessionSettings.h>
#include <anof/domain/maintenance/MaintenanceValues.h>
#include <anof/domain/sharing/SharingSettings.h>
#include <anof/domain/transfer/TransferPolicySettings.h>
#include <anof/domain/transfer/TransferValues.h>
#include <anof/domain/transfer/UploadSettings.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

namespace anof {

/// 配置的公共默认值与受检范围；不引入 TOML、HTTP 或数据库实现类型。
struct ContentConfiguration {
    ContentFormat format = ContentFormat::Plain;
    std::filesystem::path keyFile;
};

/// 核对内容保护配置的字段组合，密钥与实例绑定另行检查。
Result<void> validateContentConfiguration(const ContentConfiguration&, const std::filesystem::path& root = {});

/// 汇总从实例配置加载的运行参数，启动前须与持久格式核对。
struct InstanceConfiguration {
    std::string listenAddress = "127.0.0.1";
    std::uint16_t port = 8080;
    bool developmentHttp = false;
    std::size_t metadataQueue = 256;
    std::size_t httpInFlight = 128;
    double shutdownGraceSeconds = 30;
    DiskSafetyPolicy diskSafety;
    bool webEnabled = false;
    std::string publicOrigin;
    std::vector<std::string> trustedProxies;
    AuditRetentionDays auditRetentionDays = AuditRetentionDays::from(90).value();
    AuditBatchSize auditBatchSize = AuditBatchSize::from(200).value();
    TransferPolicySettings transferPolicy{};
    UploadSettings uploads{};
    ContentConfiguration content{};
    SharingSettings sharing{};
    SessionSettings sessions{};
};

/// 成功取得后独占整个实例，析构释放；不得删除锁文件或以 PID 文件代替内核锁。
/// root 是已校验的绝对目录，包含 .anof；持有者保证期间目录不被服务账户之外的主体替换。
class InstanceLease {
public:
    virtual ~InstanceLease() = default;
    virtual const std::filesystem::path& root() const noexcept = 0;
};

/// 为实例操作取得独占使用权，持有期覆盖相关后台工作。
class InstanceLockProvider {
public:
    virtual ~InstanceLockProvider() = default;

    /// 非阻塞竞争；已占用返回 Conflict。不得创建缺失实例或返回空的成功值。
    virtual Result<std::unique_ptr<InstanceLease>> acquire(const std::filesystem::path& root) = 0;
};

/// 解析实例配置并报告无效设置，供启动与维护共用。
class InstanceConfigurationLoader {
public:
    virtual ~InstanceConfigurationLoader() = default;

    /// 从锁定的实例目录加载配置。
    /// 仅在持锁期间读取；实现负责文件类型、权限、有界读取及语法检查。
    virtual Result<InstanceConfiguration> load(const InstanceLease& lease) = 0;
};

/// 为启动或离线维护提供实例状态检查入口。
class InstanceMaintenance {
public:
    virtual ~InstanceMaintenance() = default;

    /// 监听前的同步维护阶段。核对已有实例格式及元数据版本/完整性，并在返回前关闭维护连接。
    /// 不创建实例、账户或默认凭据，不静默升级/降级数据库；升级需要另行显式维护入口。
    virtual Result<void> verify(const InstanceLease& lease) = 0;
};

}  // namespace anof
