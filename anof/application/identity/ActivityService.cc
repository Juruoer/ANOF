#include <anof/application/identity/ActivityService.h>
#include <anof/application/ports/AccountDeletionStore.h>

namespace anof {
namespace {
template <class Event>
Result<Page<Event, ActivityCursor>> events(MetadataStore& store, Clock& clock, AuditRetentionDays days, QueryBudget budget,
                                           const RequestContext& context, const ActivityFilter& filter, std::optional<UserId> target, std::optional<UserId> related) {
    constexpr bool admin = std::is_same_v<Event, AdminAuditEvent>;
    auto opened = store.beginRead();
    if (!opened) return opened.error();
    auto& view = *opened.value();
    auto now = clock.now();
    auto actor = view.authorization().requireActiveSession(context.credential, now);
    if (!actor) return actor.error();
    if ((admin || target) && actor.value().role != UserRole::Administrator) return ErrorCode::Forbidden;
    if (!validActivityTime(now)) return ErrorCode::InternalError;
    if (target) {
        // 普通资料会排除正在注销和已注销的账户，只有生命周期能区分墓碑与未知 ID。
        auto* deletion = dynamic_cast<AccountDeletionReadSnapshot*>(&view);
        if (!deletion) return ErrorCode::InternalError;
        auto state = deletion->deletions().lifecycle(*target);
        if (!state) return state.error();
        if (!state.value()) return ErrorCode::NotFound;
    }
    auto settings = view.settings().get();
    if (!settings) return settings.error();
    if (!settings.value()) return ErrorCode::IntegrityError;
    auto scope = admin ? ActivityScope::Admin : (target ? ActivityScope::Member : ActivityScope::Self);
    ActivityBinding binding{ settings.value()->instanceId, actor.value().userId, scope, target, related,
                             filter.category, filter.type, filter.from, filter.to, filter.limit };
    if (!binding.valid() || (filter.cursor && !filter.cursor->matches(binding))) return ErrorCode::InvalidArgument;
    ActivityQuery query{ binding, {}, now - std::chrono::hours(days.value() * 24), budget };
    if (filter.cursor) query.after = filter.cursor->after;
    auto* reader = dynamic_cast<ActivityReader*>(&view);
    if (!reader) return ErrorCode::InternalError;
    auto result = [&] {
        if constexpr (admin)
            return reader->auditEvents(query);
        else
            return reader->securityEvents(query);
    }();
    if (!result) return result.error();
    Page<Event, ActivityCursor> page{ std::move(result.value().items), {} };
    if (result.value().next) page.next = ActivityCursor{ binding, *result.value().next };
    return page;
}
}  // namespace
Result<SecurityEventPage> ActivityService::execute(const RequestContext& ctx, const SecurityEventsCommand& cmd) {
    return events<SecurityEvent>(store_, clock_, days_, budget_, ctx, cmd.filter, cmd.target, {});
}
Result<AdminAuditPage> ActivityService::execute(const RequestContext& ctx, const AuditEventsCommand& cmd) {
    return events<AdminAuditEvent>(store_, clock_, days_, budget_, ctx, cmd.filter, {}, cmd.related);
}
Result<StorageComposition> ActivityService::execute(const RequestContext& ctx, StorageStatisticsCommand) {
    auto opened = store_.beginRead();
    if (!opened) return opened.error();
    auto& view = *opened.value();
    auto now = clock_.now();
    auto actor = view.authorization().requireActiveSession(ctx.credential, now);
    if (!actor) return actor.error();
    if (actor.value().role != UserRole::Administrator) return ErrorCode::Forbidden;
    auto* reader = dynamic_cast<ActivityReader*>(&view);
    if (!reader || !validActivityTime(now)) return ErrorCode::InternalError;
    return reader->storageComposition(now, budget_);
}
Result<void> recordFailedLogin(MetadataStore& store, const FailedLoginSample& sample) {
    auto opened = store.beginWrite();
    if (!opened) return opened.error();
    auto& tx = *opened.value();
    auto* repository = dynamic_cast<FailedLoginRepository*>(&tx.identityAudit());
    if (!repository) return ErrorCode::InternalError;
    auto written = repository->appendIfCurrent(sample);
    if (!written) return written.error();
    if (!written.value()) return {};
    return tx.commit();
}
}  // namespace anof
