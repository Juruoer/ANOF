#include <anof/application/ports/UploadCapacityRepository.h>
#include <anof/application/transfer/PolicyService.h>

namespace anof {
namespace {
/// 将用户上传覆盖与实例上限合并，保留配置值以便核对条件更新。
Result<UploadConcurrencyView> concurrency(TransferPolicyReader& r, InstanceId instance, UserId user,
                                          const TransferPolicySettings& cfg) {
    auto v = r.uploadLimit(user);
    if (!v) return v.error();
    return UploadConcurrencyView{ { instance, user, v.value().revision, cfg.defaultUploads, cfg.instanceMax },
                                  v.value().value,
                                  resolveAdmission(cfg, v.value().value, {}, {}).uploads };
}

/// 单独解析下载并发数，避免沿用同一账户的上传名额。
Result<DownloadConcurrencyView> downloadConcurrency(TransferPolicyReader& r, InstanceId instance, UserId user,
                                                    const TransferPolicySettings& cfg) {
    auto* repo = dynamic_cast<DownloadConcurrencyReader*>(&r);
    if (!repo) return ErrorCode::InternalError;
    auto v = repo->downloadLimit(user);
    if (!v) return v.error();
    return DownloadConcurrencyView{ { instance, user, v.value().revision, cfg.downloadsPerUser, cfg.instanceDownloads },
                                    v.value().value,
                                    resolveAdmission(cfg, {}, {}, {}, v.value().value).downloads };
}

}  // namespace
/// 以启动配置为基础，逐方向应用在线默认速率。
Result<RateDefaultsView> readRateDefaults(TransferPolicyReader& r, InstanceId instance, const TransferPolicySettings& cfg) {
    auto v = r.instanceRates();
    if (!v) return v.error();
    return RateDefaultsView{ { instance, v.value().revision, cfg.defaultRates }, v.value().value, resolveRates(cfg.defaultRates, v.value().value) };
}
namespace {

/// 先解析默认值，再合并个人速率，同时保留两层设置的版本。
Result<UserRatesView> rates(TransferPolicyReader& r, InstanceId instance, UserId user, const TransferPolicySettings& cfg) {
    auto d = readRateDefaults(r, instance, cfg);
    if (!d) return d.error();
    auto v = r.userRates(user);
    if (!v) return v.error();
    return UserRatesView{ { d.value().tag, user, v.value().revision }, d.value().effective, v.value().value, resolveRates(d.value().effective, v.value().value) };
}

/// 除在线版本外还要核对启动配置，否则重启后旧条件可能指向不同的默认速率。
bool matches(const RateDefaultsTag& a, const RateDefaultsTag& b) {
    return a.instance == b.instance && a.revision == b.revision && a.configured.upload == b.configured.upload &&
           a.configured.download == b.configured.download;
}
}  // namespace

Result<TransferAdmissionPolicy> readAdmission(TransferPolicyReader& r, UserId user, const TransferPolicySettings& cfg) {
    auto limit = r.uploadLimit(user);
    if (!limit) return limit.error();
    auto d = r.instanceRates();
    if (!d) return d.error();
    auto u = r.userRates(user);
    if (!u) return u.error();
    auto* repo = dynamic_cast<DownloadConcurrencyReader*>(&r);
    if (!repo) return ErrorCode::InternalError;
    auto download = repo->downloadLimit(user);
    if (!download) return download.error();
    return resolveAdmission(cfg, limit.value().value, d.value().value, u.value().value, download.value().value);
}

template <class View, class F>
Result<View> PolicyService::read(const RequestContext& ctx, bool admin, F f) {
    auto opened = store_.beginTransferRead();
    if (!opened) return opened.error();
    auto& tx = *opened.value();
    auto actor = tx.authorization().requireActiveSession(ctx.credential, clock_.now());
    if (!actor) return actor.error();
    if (admin && actor.value().role != UserRole::Administrator) return ErrorCode::Forbidden;
    auto id = tx.settings().get();
    if (!id) return id.error();
    if (!id.value()) return ErrorCode::IntegrityError;
    auto* repo = dynamic_cast<TransferPolicyReader*>(&tx);
    if (!repo) return ErrorCode::InternalError;
    return f(*repo, id.value()->instanceId, actor.value().userId);
}
template <class View, class F>
Result<View> PolicyService::write(const RequestContext& ctx, F f) {
    auto opened = store_.beginTransferWrite();
    if (!opened) return opened.error();
    auto& tx = *opened.value();
    auto actor = tx.authorization().requireActiveSession(ctx.credential, clock_.now());
    if (!actor) return actor.error();
    if (actor.value().role != UserRole::Administrator) return ErrorCode::Forbidden;
    auto id = tx.settings().get();
    if (!id) return id.error();
    if (!id.value()) return ErrorCode::IntegrityError;
    auto* repo = dynamic_cast<TransferPolicyRepository*>(&tx);
    if (!repo) return ErrorCode::InternalError;
    auto v = f(*repo, id.value()->instanceId, PolicyChangeActor{ actor.value().userId, ctx.requestId, clock_.now() });
    if (!v) return v.error();
    // 条件更新可能已经落在当前事务中。会话在此期间到期时，连同审计一起放弃。
    auto check = tx.authorization().requireActiveSession(ctx.credential, clock_.now());
    if (!check) return check.error();
    if (check.value().role != actor.value().role || check.value().userId != actor.value().userId ||
        check.value().authEpoch != actor.value().authEpoch) return ErrorCode::Unauthenticated;
    auto committed = tx.commit();
    if (!committed) return committed.error();
    return v;
}
Result<UploadConcurrencyView> PolicyService::execute(const RequestContext& ctx, GetUploadConcurrency c) {
    return read<UploadConcurrencyView>(ctx, c.target.has_value(), [&](auto& r, auto id, auto self) {
        return concurrency(r, id, c.target.value_or(self), settings_);
    });
}
Result<DownloadConcurrencyView> PolicyService::execute(const RequestContext& ctx, GetDownloadConcurrency c) {
    return read<DownloadConcurrencyView>(ctx, c.target.has_value(), [&](auto& r, auto id, auto self) {
        return downloadConcurrency(r, id, c.target.value_or(self), settings_);
    });
}
Result<UserRatesView> PolicyService::execute(const RequestContext& ctx, GetUserRates c) {
    return read<UserRatesView>(ctx, c.target.has_value(), [&](auto& r, auto id, auto self) {
        return rates(r, id, c.target.value_or(self), settings_);
    });
}
Result<RateDefaultsView> PolicyService::execute(const RequestContext& ctx, GetRateDefaults) {
    return read<RateDefaultsView>(ctx, true, [&](auto& r, auto id, auto) { return readRateDefaults(r, id, settings_); });
}
Result<UploadConcurrencyView> PolicyService::execute(const RequestContext& ctx, SetUploadConcurrency c) {
    return write<UploadConcurrencyView>(ctx, [&](auto& r, auto id, auto actor) -> Result<UploadConcurrencyView> {
        auto v = concurrency(r, id, c.target, settings_);
        if (!v) return v.error();
        auto t = std::get_if<UploadConcurrencyTag>(&c.expected);
        if (!t || t->instance != id || t->user != c.target || t->revision != v.value().tag.revision ||
            t->configured != settings_.defaultUploads || t->instanceMax != settings_.instanceMax)
            return ErrorCode::PreconditionFailed;
        auto changed = r.setUploadLimit(c.target, t->revision, c.value, actor);
        if (!changed) return changed.error();
        return concurrency(r, id, c.target, settings_);
    });
}
Result<DownloadConcurrencyView> PolicyService::execute(const RequestContext& ctx, SetDownloadConcurrency c) {
    return write<DownloadConcurrencyView>(ctx, [&](auto& r, auto id, auto actor) -> Result<DownloadConcurrencyView> {
        auto v = downloadConcurrency(r, id, c.target, settings_);
        if (!v) return v.error();
        auto t = std::get_if<DownloadConcurrencyTag>(&c.expected);
        if (!t || t->instance != id || t->user != c.target || t->revision != v.value().tag.revision ||
            t->configured != settings_.downloadsPerUser || t->instanceMax != settings_.instanceDownloads)
            return ErrorCode::PreconditionFailed;
        auto* repo = dynamic_cast<DownloadConcurrencyRepository*>(&r);
        if (!repo) return ErrorCode::InternalError;
        auto changed = repo->setDownloadLimit(c.target, t->revision, c.value, actor);
        if (!changed) return changed.error();
        return downloadConcurrency(r, id, c.target, settings_);
    });
}
Result<RateDefaultsView> PolicyService::execute(const RequestContext& ctx, SetRateDefaults c) {
    return write<RateDefaultsView>(ctx, [&](auto& r, auto id, auto actor) -> Result<RateDefaultsView> {
        auto v = readRateDefaults(r, id, settings_);
        if (!v) return v.error();
        auto t = std::get_if<RateDefaultsTag>(&c.expected);
        if (!t || !matches(*t, v.value().tag)) return ErrorCode::PreconditionFailed;
        auto changed = r.setInstanceRates(t->revision, c.value, actor);
        if (!changed) return changed.error();
        return readRateDefaults(r, id, settings_);
    });
}
Result<UserRatesView> PolicyService::execute(const RequestContext& ctx, SetUserRates c) {
    return write<UserRatesView>(ctx, [&](auto& r, auto id, auto actor) -> Result<UserRatesView> {
        auto v = rates(r, id, c.target, settings_);
        if (!v) return v.error();
        auto t = std::get_if<UserRatesTag>(&c.expected);
        if (!t || t->user != c.target || t->revision != v.value().tag.revision || !matches(t->defaults, v.value().tag.defaults))
            return ErrorCode::PreconditionFailed;
        auto changed = r.setUserRates(c.target, t->revision, c.value, actor);
        if (!changed) return changed.error();
        return rates(r, id, c.target, settings_);
    });
}
Result<UploadCapacityView> PolicyService::execute(const RequestContext& ctx, GetMyUploadCapacity) {
    auto opened = store_.beginTransferRead();
    if (!opened) return opened.error();
    auto& tx = *opened.value();
    auto actor = tx.authorization().requireActiveSession(ctx.credential, clock_.now());
    if (!actor) return actor.error();
    auto* rows = dynamic_cast<UploadCapacityReader*>(&tx.uploads());
    if (!rows) return ErrorCode::InternalError;
    auto counts = rows->userCounts(actor.value().userId);
    if (!counts) return counts.error();
    return UploadCapacityView{ counts.value().active, counts.value().records, uploads_.capacity, uploads_.time };
}
}  // namespace anof
