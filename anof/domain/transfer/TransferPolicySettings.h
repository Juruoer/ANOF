// 分别描述上传和下载的并发与速率策略，区分继承默认值和显式不限速。

#pragma once

#include <anof/core/Quantity.h>

#include <optional>

namespace anof {
/// 单方向并发名额，取值 1 至 16。
using TransferCount = Quantity<struct TransferCountTag, 1, 16>;

/// 每秒允许的 KiB 数，零表示不限速。
using TransferRate = Quantity<struct TransferRateTag, 0, 1048576>;  // KiB/s; zero is unlimited.

/// 分别指定上下行速率，两方向不共用余额。
struct TransferRates {
    TransferRate upload;
    TransferRate download;
};

/// 缺省时跟随当前默认值。显式设为零表示不限速，默认值变化时仍保留该选择。
struct TransferRateOverrides {
    std::optional<TransferRate> upload;
    std::optional<TransferRate> download;
};

/// 逐方向应用覆盖值，只有缺省的方向才继承默认值。
inline TransferRates resolveRates(TransferRates defaults, const TransferRateOverrides& overrides) {
    return { overrides.upload.value_or(defaults.upload), overrides.download.value_or(defaults.download) };
}

/// 汇总实例保护上限、用户默认并发数及速率配置。
struct TransferPolicySettings {
    TransferCount instanceMax = TransferCount::from(5).value();
    TransferCount defaultUploads = TransferCount::from(2).value();
    TransferCount downloadsPerUser = TransferCount::from(4).value();
    TransferRates defaultRates{};
    TransferCount instanceDownloads = TransferCount::from(8).value();
    TransferRates totalRates{};
};

/// 传输接纳时使用的有效策略，同时保留用户显式指定的速率。
struct TransferAdmissionPolicy {
    TransferCount uploads = TransferCount::from(2).value();
    TransferRates rates;
    TransferRateOverrides userRates{};
    TransferCount downloads = TransferCount::from(4).value();
};

/// 并发数逐方向受实例上限约束，速率按用户、在线默认、配置默认的顺序取值。
inline TransferAdmissionPolicy resolveAdmission(const TransferPolicySettings& settings,
                                                std::optional<TransferCount> uploads,
                                                const TransferRateOverrides& online,
                                                const TransferRateOverrides& user,
                                                std::optional<TransferCount> downloads = {}) {
    const auto requested = uploads.value_or(settings.defaultUploads);
    const auto limit = requested.value() < settings.instanceMax.value() ? requested : settings.instanceMax;
    const auto requestedDownloads = downloads.value_or(settings.downloadsPerUser);
    const auto downloadLimit = requestedDownloads.value() < settings.instanceDownloads.value()
                                   ? requestedDownloads
                                   : settings.instanceDownloads;
    return { limit, resolveRates(resolveRates(settings.defaultRates, online), user), user, downloadLimit };
}
}  // namespace anof
