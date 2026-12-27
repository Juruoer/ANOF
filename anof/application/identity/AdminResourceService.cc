#include <anof/application/identity/AdminResourceService.h>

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
    auto change = tx.settings().replaceQuotaDefaults(command.expected, command.value);
    if (!change) return change.error();
    const auto& current = change.value().current;
    if (change.value().changed) {
        auto audit = tx.identityAudit().append({ context.requestId, clock_.now(), QuotaDefaultsChanged{ actor.value(), current.tag.instance } });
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

Result<InstanceTransferLimits> AdminResourceService::execute(const RequestContext& context, GetInstanceTransferLimits) {
    auto read = store_.beginRead();
    if (!read) return read.error();
    auto actor = administrator(read.value()->authorization(), context, clock_);
    if (!actor) return actor.error();
    return limits_;
}
}  // namespace anof
