#pragma once

#include <anof/application/RequestContext.h>
#include <anof/domain/transfer/UploadSettings.h>
#include <anof/application/ports/TaskDispatcher.h>
#include <anof/application/ports/TransferPolicyRepository.h>

namespace anof {
struct UploadConcurrencyTag {
    InstanceId instance;
    UserId user;
    Revision revision;
    TransferCount configured;
    TransferCount instanceMax;
};
struct DownloadConcurrencyTag {
    InstanceId instance;
    UserId user;
    Revision revision;
    TransferCount configured;
    TransferCount instanceMax;
};
struct RateDefaultsTag {
    InstanceId instance;
    Revision revision;
    TransferRates configured;
};
struct UserRatesTag {
    RateDefaultsTag defaults;
    UserId user;
    Revision revision;
};
using TransferPolicyCondition = std::variant<UploadConcurrencyTag, RateDefaultsTag, UserRatesTag, DownloadConcurrencyTag>;
struct UploadConcurrencyView {
    UploadConcurrencyTag tag;
    std::optional<TransferCount> overrideValue;
    TransferCount effective;
};
struct DownloadConcurrencyView {
    DownloadConcurrencyTag tag;
    std::optional<TransferCount> overrideValue;
    TransferCount effective;
};
struct UploadCapacityView {
    std::uint64_t activeCount;
    std::uint64_t recordCount;
    UploadCapacityLimits limits;
    UploadLifetimePolicy time;
};
struct RateDefaultsView {
    RateDefaultsTag tag;
    TransferRateOverrides overrides;
    TransferRates effective;
};
struct UserRatesView {
    UserRatesTag tag;
    TransferRates defaults;
    TransferRateOverrides overrides;
    TransferRates effective;
};

// Empty target selects the authenticated self route. An explicit user always requires admin.
struct GetUploadConcurrency { std::optional<UserId> target; };
struct GetUserRates { std::optional<UserId> target; };
struct GetRateDefaults {};
struct GetMyUploadCapacity {};
struct GetDownloadConcurrency { std::optional<UserId> target; };
struct SetDownloadConcurrency {
    UserId target;
    TransferPolicyCondition expected;
    std::optional<TransferCount> value;
};
struct SetUploadConcurrency {
    UserId target;
    TransferPolicyCondition expected;
    std::optional<TransferCount> value;
};
struct SetRateDefaults {
    TransferPolicyCondition expected;
    TransferRateOverrides value;
};
struct SetUserRates {
    UserId target;
    TransferPolicyCondition expected;
    TransferRateOverrides value;
};
class TransferCapacityDispatcher {
public:
    virtual ~TransferCapacityDispatcher() = default;
    virtual TaskSubmission submit(RequestContext, GetMyUploadCapacity, Completion<UploadCapacityView>) = 0;
    virtual TaskSubmission submit(RequestContext, GetDownloadConcurrency, Completion<DownloadConcurrencyView>) = 0;
    virtual TaskSubmission submit(RequestContext, SetDownloadConcurrency, Completion<DownloadConcurrencyView>) = 0;
};
class TransferPolicyDispatcher {
public:
    virtual ~TransferPolicyDispatcher() = default;
    virtual TaskSubmission submit(RequestContext, GetUploadConcurrency, Completion<UploadConcurrencyView>) = 0;
    virtual TaskSubmission submit(RequestContext, SetUploadConcurrency, Completion<UploadConcurrencyView>) = 0;
    virtual TaskSubmission submit(RequestContext, GetRateDefaults, Completion<RateDefaultsView>) = 0;
    virtual TaskSubmission submit(RequestContext, SetRateDefaults, Completion<RateDefaultsView>) = 0;
    virtual TaskSubmission submit(RequestContext, GetUserRates, Completion<UserRatesView>) = 0;
    virtual TaskSubmission submit(RequestContext, SetUserRates, Completion<UserRatesView>) = 0;
};
}  // namespace anof
