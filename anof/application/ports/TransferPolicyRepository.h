#pragma once

#include <anof/core/Clock.h>
#include <anof/core/Id.h>
#include <anof/domain/transfer/TransferPolicySettings.h>

#include <variant>

namespace anof {
template <class T>
struct VersionedTransferSetting {
    T value;
    Revision revision;
};
using ConcurrencyLimitSetting = VersionedTransferSetting<std::optional<TransferCount>>;
using UploadLimitSetting = ConcurrencyLimitSetting;
using RateSetting = VersionedTransferSetting<TransferRateOverrides>;

struct PolicyChangeActor {
    UserId administrator;
    RequestId request;
    UtcTime observedAt;
};

struct UploadConcurrencyChanged {
    UserId target;
    ConcurrencyLimitSetting previous;
    ConcurrencyLimitSetting current;
};
struct DownloadConcurrencyChanged {
    UserId target;
    ConcurrencyLimitSetting previous;
    ConcurrencyLimitSetting current;
};
struct RateDefaultsChanged {
    RateSetting previous;
    RateSetting current;
};
struct UserRatesChanged {
    UserId target;
    RateSetting previous;
    RateSetting current;
};
struct TransferPolicyEvent {
    PolicyChangeActor actor;
    std::variant<UploadConcurrencyChanged, RateDefaultsChanged, UserRatesChanged, DownloadConcurrencyChanged> change;
};

// Borrow on the existing metadata read snapshot / write transaction.
class DownloadConcurrencyReader {
public:
    virtual ~DownloadConcurrencyReader() = default;
    virtual Result<ConcurrencyLimitSetting> downloadLimit(UserId) = 0;
};
class DownloadConcurrencyRepository : public DownloadConcurrencyReader {
public:
    virtual Result<ConcurrencyLimitSetting> setDownloadLimit(UserId, Revision, std::optional<TransferCount>, PolicyChangeActor) = 0;
};

// Additional capability of the existing metadata snapshots and transactions.
// Borrow on the same connection as session/target checks, including PATCH/create.
class TransferPolicyReader {
public:
    virtual ~TransferPolicyReader() = default;
    virtual Result<ConcurrencyLimitSetting> uploadLimit(UserId) = 0;
    virtual Result<RateSetting> instanceRates() = 0;
    virtual Result<RateSetting> userRates(UserId) = 0;
};
class TransferPolicyRepository : public TransferPolicyReader {
public:
    // Check revision even for no-op; append the corresponding audit only on change.
    // Clearing an override must retain its advanced revision.
    virtual Result<ConcurrencyLimitSetting> setUploadLimit(UserId, Revision, std::optional<TransferCount>, PolicyChangeActor) = 0;
    virtual Result<RateSetting> setInstanceRates(Revision, TransferRateOverrides, PolicyChangeActor) = 0;
    virtual Result<RateSetting> setUserRates(UserId, Revision, TransferRateOverrides, PolicyChangeActor) = 0;
};
}  // namespace anof
