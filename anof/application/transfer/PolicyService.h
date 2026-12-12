#pragma once
#include <anof/application/ports/TransferMetadataStore.h>
#include <anof/application/ports/TransferPolicyDispatcher.h>

namespace anof {
Result<TransferAdmissionPolicy> readAdmission(TransferPolicyReader&, UserId, const TransferPolicySettings&);

class PolicyService {
public:
    PolicyService(TransferMetadataStore& store, Clock& clock, TransferPolicySettings settings, UploadSettings uploads = {})
        : store_(store), clock_(clock), settings_(settings), uploads_(uploads) {}
    Result<UploadCapacityView> execute(const RequestContext&, GetMyUploadCapacity);
    Result<DownloadConcurrencyView> execute(const RequestContext&, GetDownloadConcurrency);
    Result<DownloadConcurrencyView> execute(const RequestContext&, SetDownloadConcurrency);
    Result<UploadConcurrencyView> execute(const RequestContext&, GetUploadConcurrency);
    Result<UploadConcurrencyView> execute(const RequestContext&, SetUploadConcurrency);
    Result<RateDefaultsView> execute(const RequestContext&, GetRateDefaults);
    Result<RateDefaultsView> execute(const RequestContext&, SetRateDefaults);
    Result<UserRatesView> execute(const RequestContext&, GetUserRates);
    Result<UserRatesView> execute(const RequestContext&, SetUserRates);

private:
    template<class View, class F>
    Result<View> read(const RequestContext&, bool admin, F);
    template<class View, class F>
    Result<View> write(const RequestContext&, F);
    TransferMetadataStore& store_;
    Clock& clock_;
    TransferPolicySettings settings_;
    UploadSettings uploads_;
};
}  // namespace anof
