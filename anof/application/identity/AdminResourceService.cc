#include <anof/application/identity/AdminResourceService.h>
#include <anof/application/ports/ShareRepository.h>
#include <anof/application/transfer/PolicyService.h>
#include <anof/application/transfer/UploadService.h>

namespace anof {
namespace {
Result<UserId> administrator(AuthorizationReader& auth, const RequestContext& context, Clock& clock) {
    auto actor = auth.requireActiveSession(context.credential, clock.now());
    if (!actor) return actor.error();
    if (actor.value().role != UserRole::Administrator) return ErrorCode::Forbidden;
    return actor.value().userId;
}
}  // namespace

Result<QuotaDefaultsView> AdminResourceService::execute(const RequestContext& context, GetQuotaDefaults) {
    auto read = store_.beginRead();
    if (!read) return read.error();
    auto actor = administrator(read.value()->authorization(), context, clock_);
    if (!actor) return actor.error();
    auto row = read.value()->settings().get();
    if (!row) return row.error();
    if (!row.value()) return ErrorCode::IntegrityError;
    return quotaDefaultsView(*row.value());
}

Result<QuotaDefaultsView> AdminResourceService::execute(const RequestContext& context, const SetQuotaDefaults& command) {
    auto opened = store_.beginWrite();
    if (!opened) return opened.error();
    auto& tx = *opened.value();
    auto actor = administrator(tx.authorization(), context, clock_);
    if (!actor) return actor.error();
    auto row = tx.settings().get();
    if (!row) return row.error();
    if (!row.value()) return ErrorCode::IntegrityError;
    auto before = quotaDefaultsView(*row.value());
    if (!before) return before.error();
    auto change = tx.settings().replaceQuotaDefaults(command.expected, command.value);
    if (!change) return change.error();
    const auto& current = change.value().current;
    if (change.value().changed) {
        auto audit = tx.identityAudit().append({ context.requestId, clock_.now(), QuotaDefaultsChanged{ actor.value(), current.tag.instance, SettingChange<QuotaDefaults>{ before.value().value, current.value } } });
        if (!audit) return audit.error();
    }
    // 即使新旧额度相同，提交前也必须确认管理员会话仍然有效。
    auto final = administrator(tx.authorization(), context, clock_);
    if (!final) return final.error();
    if (final.value() != actor.value()) return ErrorCode::Unauthenticated;
    auto committed = tx.commit();
    if (!committed) return committed.error();
    return current;
}

Result<void> AdminResourceService::authorizeRuntime(const RequestContext& context) {
    auto read = store_.beginRead();
    if (!read) return read.error();
    auto actor = administrator(read.value()->authorization(), context, clock_);
    if (!actor) return actor.error();
    return {};
}
Result<AdminOverview> AdminResourceService::overview(const RequestContext& ctx, const TransferPolicySettings& policy, const SharingSettings& sharing) {
    auto* store = dynamic_cast<TransferMetadataStore*>(&store_);
    if (!store) return ErrorCode::InternalError;
    auto read = store->beginTransferRead();
    if (!read) return read.error();
    auto& view = *read.value();
    auto actor = administrator(view.authorization(), ctx, clock_);
    if (!actor) return actor.error();
    auto* shares = dynamic_cast<ShareReader*>(&view);
    auto* policies = dynamic_cast<TransferPolicyReader*>(&view);
    if (!shares || !policies) return ErrorCode::InternalError;
    auto now = clock_.now();
    auto row = view.settings().get();
    if (!row) return row.error();
    if (!row.value()) return ErrorCode::IntegrityError;
    auto& settings = *row.value();
    auto quotas = quotaDefaultsView(settings);
    if (!quotas) return quotas.error();
    auto users = view.users().countUsers();
    if (!users) return users.error();
    auto counts = shares->shareCounts(actor.value(), now);
    if (!counts) return counts.error();
    auto rates = readRateDefaults(*policies, settings.instanceId, policy);
    if (!rates) return rates.error();
    auto storage = readStorage(view, settings.instanceId);
    if (!storage) return storage.error();
    return AdminOverview{ users.value(), settings.maxUsers, static_cast<std::size_t>(counts.value().total.value()), now, {}, storage.value(), quotas.value(), rates.value(), limits_, sharing };
}
}  // namespace anof
