#pragma once

#include <anof/core/Quantity.h>

#include <optional>

namespace anof {
using TransferCount = Quantity<struct TransferCountTag, 1, 16>;
using TransferRate = Quantity<struct TransferRateTag, 0, 1048576>;  // KiB/s; zero is unlimited.

struct TransferRates {
    TransferRate upload;
    TransferRate download;
};
struct TransferRateOverrides {
    std::optional<TransferRate> upload;
    std::optional<TransferRate> download;
};
inline TransferRates resolveRates(TransferRates defaults, const TransferRateOverrides& overrides) {
    return {overrides.upload.value_or(defaults.upload), overrides.download.value_or(defaults.download)};
}
struct TransferPolicySettings {
    TransferCount instanceMax = TransferCount::from(5).value();
    TransferCount defaultUploads = TransferCount::from(2).value();
    TransferCount downloadsPerUser = TransferCount::from(2).value();
    TransferRates defaultRates{};
};
struct TransferAdmissionPolicy {
    TransferCount uploads = TransferCount::from(2).value();
    TransferRates rates;
    TransferRateOverrides userRates{};
};
inline TransferAdmissionPolicy resolveAdmission(const TransferPolicySettings& settings,
                                                std::optional<TransferCount> uploads,
                                                const TransferRateOverrides& online,
                                                const TransferRateOverrides& user) {
    const auto requested = uploads.value_or(settings.defaultUploads);
    const auto limit = requested.value() < settings.instanceMax.value() ? requested : settings.instanceMax;
    return {limit, resolveRates(resolveRates(settings.defaultRates, online), user), user};
}
}  // namespace anof
