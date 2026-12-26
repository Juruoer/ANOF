#include <anof/domain/instance/QuotaDefaults.h>

namespace anof {
Result<QuotaDefaults> QuotaDefaults::from(QuotaDelta privateSpace, QuotaDelta contribution) {
    if (privateSpace.nodes.value() == 0 || contribution.nodes.value() == 0) return ErrorCode::InvalidArgument;
    return QuotaDefaults(privateSpace, contribution);
}

Result<QuotaDefaultsView> quotaDefaultsView(const InstanceSettings& settings) {
    auto value = QuotaDefaults::from(settings.defaultPrivate, settings.defaultContribution);
    if (!value) return ErrorCode::IntegrityError;
    return QuotaDefaultsView{ { settings.instanceId, settings.revision }, value.value() };
}

Result<QuotaDefaultsChange> planQuotaDefaultsChange(const InstanceSettings& settings, QuotaDefaultsTag expected, const QuotaDefaults& value) {
    auto current = quotaDefaultsView(settings);
    if (!current) return current.error();
    if (!(current.value().tag == expected)) return ErrorCode::PreconditionFailed;
    if (current.value().value == value) return QuotaDefaultsChange{ current.value(), false };
    auto next = settings.revision.add(1);
    if (!next) return next.error();
    return QuotaDefaultsChange{ { { settings.instanceId, next.value() }, value }, true };
}
}  // namespace anof
