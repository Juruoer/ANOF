// 读取和条件更新并发限制、默认速率及成员覆盖值。

#pragma once

#include <anof/core/Clock.h>
#include <anof/core/Id.h>
#include <anof/domain/transfer/TransferPolicySettings.h>

#include <variant>

namespace anof {
/// 将策略值绑定到读取时的版本，供条件写入。
template <class T>
struct VersionedTransferSetting {
    T value;
    Revision revision;
};

/// 并发覆盖值为空表示继承，仍要保留对应版本。
using ConcurrencyLimitSetting = VersionedTransferSetting<std::optional<TransferCount>>;

/// 上传方向的并发设置，下载方向单独维护。
using UploadLimitSetting = ConcurrencyLimitSetting;

/// 分别保存两个方向的速率覆盖及其共同版本。
using RateSetting = VersionedTransferSetting<TransferRateOverrides>;

/// 将策略变更关联到管理员、请求和观察时间。
struct PolicyChangeActor {
    UserId administrator;
    RequestId request;
    UtcTime observedAt;
};

/// 记录目标用户上传并发数的变更前后值。
struct UploadConcurrencyChanged {
    UserId target;
    ConcurrencyLimitSetting previous;
    ConcurrencyLimitSetting current;
};

/// 记录目标用户下载并发数的变更前后值。
struct DownloadConcurrencyChanged {
    UserId target;
    ConcurrencyLimitSetting previous;
    ConcurrencyLimitSetting current;
};

/// 保留在线默认速率调整前后的版本和覆盖值。
struct RateDefaultsChanged {
    RateSetting previous;
    RateSetting current;
};

/// 记录一个账户两个方向的速率设置变化。
struct UserRatesChanged {
    UserId target;
    RateSetting previous;
    RateSetting current;
};

/// 将策略操作人和本次实际变化一起写入审计。
struct TransferPolicyEvent {
    PolicyChangeActor actor;
    std::variant<UploadConcurrencyChanged, RateDefaultsChanged, UserRatesChanged, DownloadConcurrencyChanged> change;
};

/// 只在当前元数据只读快照或写事务内借用。
class DownloadConcurrencyReader {
public:
    virtual ~DownloadConcurrencyReader() = default;

    /// 读取用户下载并发覆盖及其版本，空值表示继承。
    virtual Result<ConcurrencyLimitSetting> downloadLimit(UserId) = 0;
};

/// 按版本更新下载方向的用户覆盖值。
class DownloadConcurrencyRepository : public DownloadConcurrencyReader {
public:
    /// 按版本替换下载覆盖并记录本次管理员操作。
    virtual Result<ConcurrencyLimitSetting> setDownloadLimit(UserId, Revision, std::optional<TransferCount>, PolicyChangeActor) = 0;
};

/// 策略仓储由现有元数据快照或事务提供。
/// 包括 PATCH 和上传登记在内，策略与会话、目标检查必须共用连接。
class TransferPolicyReader {
public:
    virtual ~TransferPolicyReader() = default;

    /// 读取用户上传并发覆盖及其版本。
    virtual Result<ConcurrencyLimitSetting> uploadLimit(UserId) = 0;

    /// 读取在线默认速率覆盖，配置文件的默认值由应用层合并。
    virtual Result<RateSetting> instanceRates() = 0;

    /// 读取用户显式设置的双向速率，区分零和未配置。
    virtual Result<RateSetting> userRates(UserId) = 0;
};

/// 管理上传并发及速率配置的读写与审计。
class TransferPolicyRepository : public TransferPolicyReader {
public:
    /// 即使没有变化也要校验版本，仅在实际修改时追加审计。
    /// 清除覆盖值时仍须保留递增后的版本，防止旧条件再次生效。
    virtual Result<ConcurrencyLimitSetting> setUploadLimit(UserId, Revision, std::optional<TransferCount>, PolicyChangeActor) = 0;

    /// 按版本替换在线默认速率并记录变更。
    virtual Result<RateSetting> setInstanceRates(Revision, TransferRateOverrides, PolicyChangeActor) = 0;

    /// 按版本替换用户速率覆盖，保留未设置方向的继承语义。
    virtual Result<RateSetting> setUserRates(UserId, Revision, TransferRateOverrides, PolicyChangeActor) = 0;
};
}  // namespace anof
