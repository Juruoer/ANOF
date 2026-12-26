#pragma once

#include <anof/application/ports/AdminResourceDispatcher.h>
#include <anof/application/ports/MetadataStore.h>

namespace anof {
class AdminResourceService {
public:
    AdminResourceService(MetadataStore& store, Clock& clock, InstanceTransferLimits limits)
        : store_(store), clock_(clock), limits_(limits) {}

    Result<QuotaDefaultsView> execute(const RequestContext&, GetQuotaDefaults);
    Result<QuotaDefaultsView> execute(const RequestContext&, const SetQuotaDefaults&);
    Result<InstanceTransferLimits> execute(const RequestContext&, GetInstanceTransferLimits);

private:
    MetadataStore& store_;
    Clock& clock_;
    InstanceTransferLimits limits_;
};
}  // namespace anof
