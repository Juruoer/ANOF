#include <anof/application/identity/AccountService.h>
#include <anof/application/ports/DeletionListingStore.h>
#include <anof/application/ports/UploadCapacityRepository.h>

namespace anof {
namespace {
/// 检查会话与所需角色。批量处理还要保证本项与批次开始时的操作者一致。
Result<Principal> authorize(AuthorizationReader& reader, const RequestContext& context, Clock& clock, bool admin = false, const Principal* expected = nullptr) {
    auto user = reader.requireActiveSession(context.credential, clock.now());
    if (!user) return user.error();
    if (expected && (user.value().userId != expected->userId || user.value().authEpoch != expected->authEpoch ||
                     user.value().role != expected->role)) return ErrorCode::Unauthenticated;
    if (admin && user.value().role != UserRole::Administrator) return ErrorCode::Forbidden;
    return user;
}

/// 在原事务内重新核验身份，拒绝代次或角色已经改变的会话。
Result<void> recheck(MetadataTransaction& tx, const RequestContext& context, Clock& clock, const Principal& initial) {
    auto user = authorize(tx.authorization(), context, clock);
    if (!user) return user.error();
    if (user.value().userId != initial.userId || user.value().authEpoch != initial.authEpoch || user.value().role != initial.role)
        return ErrorCode::Unauthenticated;
    return {};
}

/// 返回已找到的资料，调用方根据目标缺失的业务含义指定错误。
Result<UserProfile> profile(UserReader& users, UserId id, ErrorCode missing = ErrorCode::NotFound) {
    auto found = users.find(id);
    if (!found) return found.error();
    if (!found.value()) return missing;
    return std::move(*found.value());
}

/// 读取管理视图并核对私有空间归属，避免把不一致的空间标识返回给管理员。
Result<AdminUserView> adminView(UserReader& users, SpaceReader& spaces, UserId id) {
    auto user = profile(users, id);
    if (!user) return user.error();
    auto space = spaces.findPrivate(id);
    if (!space) return space.error();
    if (!space.value() || space.value()->kind != SpaceKind::Private || space.value()->ownerId != id)
        return ErrorCode::IntegrityError;
    return AdminUserView{ std::move(user).value(), space.value()->id };
}

/// 只接受绑定到当前用户和版本的更新条件，拒绝其他资源的条件。
Result<void> match(const AccountCondition& expected, const UserProfile& user) {
    auto value = std::get_if<UserCondition>(&expected);
    if (!value || value->id != user.id || value->revision != user.revision) return ErrorCode::PreconditionFailed;
    return {};
}

/// 定位额度及其关联的账户或空间，供查询和修改共用。
Result<ManagedQuota> quota(UserReader& users, SpaceReader& spaces, QuotaReader& quotas, const QuotaScope& scope) {
    const auto spaceId = std::visit([](const auto& value) { return value.spaceId; }, scope);
    auto space = spaces.find(spaceId);
    if (!space) return space.error();
    if (!space.value()) return ErrorCode::NotFound;
    if (auto contribution = std::get_if<PublicContributionQuota>(&scope)) {
        if (space.value()->kind != SpaceKind::Public) return ErrorCode::NotFound;
        auto user = profile(users, contribution->userId);
        if (!user) return user.error();
    }
    auto found = quotas.get(scope);
    if (!found) return found.error();
    return ManagedQuota{ scope, found.value() };
}

/// 区分本人注销和管理操作，核对申请人是否有权处理目标账户。
template <class View>
Result<UserProfile> deletionTarget(View& view, const Principal& actor,
                                   const std::variant<DeleteOwnAccount, DeleteManagedAccount>& scope,
                                   const AccountCondition& expected) {
    const auto* managed = std::get_if<DeleteManagedAccount>(&scope);
    if (managed && actor.role != UserRole::Administrator) return ErrorCode::Forbidden;
    auto id = managed ? managed->target : actor.userId;
    auto state = view.deletions().lifecycle(id);
    if (!state) return state.error();
    if (!state.value()) return ErrorCode::NotFound;
    if (*state.value() != AccountLifecycle::Registered) return ErrorCode::PreconditionFailed;
    auto user = profile(view.users(), id, ErrorCode::IntegrityError);
    if (!user) return user.error();
    if (user.value().role == UserRole::Administrator) return ErrorCode::Forbidden;
    auto condition = match(expected, user.value());
    if (!condition) return condition.error();
    return user;
}

/// 保存操作者的验密依据，后续密码计算不持有当前事务。
Result<PasswordChangePreparation> passwordPreparation(UserReader& users, const Principal& actor) {
    auto caller = profile(users, actor.userId, ErrorCode::IntegrityError);
    if (!caller) return caller.error();
    auto password = users.findPasswordById(actor.userId);
    if (!password) return password.error();
    if (!password.value()) return ErrorCode::IntegrityError;
    return PasswordChangePreparation{ std::move(caller.value().login), std::move(*password.value()) };
}

/// 持久登记注销请求，后续文件清理由后台依据任务阶段推进。
Result<AccountDeletionStatus> acceptDeletion(AccountDeletionTransaction& tx, const RequestContext& context,
                                             const Principal& actor, const UserProfile& target, UtcTime now) {
    // 同一提交冻结在途 generation。在线与离线恢复均使用这个持久意图决定是否允许发布。
    auto* rows = dynamic_cast<UploadCapacityRepository*>(&tx.uploads());
    if (!rows) return ErrorCode::InternalError;
    auto cancelled = rows->markUserCancellation(target.id);
    if (!cancelled) return cancelled.error();
    auto task = tx.deletions().accept({ target.id, target.revision, actor.userId, context.requestId, now });
    if (!task) return task.error();
    auto committed = tx.commit();
    if (!committed) return committed.error();
    return task.value().status;
}
}  // namespace
Result<UserProfile> AccountService::execute(const RequestContext& context, UpdateDisplayNameCommand command) {
    auto opened = store_.beginWrite();
    if (!opened) return opened.error();
    auto tx = std::move(opened).value();
    if (!tx) return ErrorCode::InternalError;
    auto actor = authorize(tx->authorization(), context, clock_);
    if (!actor) return actor.error();
    auto before = profile(tx->users(), actor.value().userId, ErrorCode::IntegrityError);
    if (!before) return before.error();
    if (auto matched = match(command.expected, before.value()); !matched) return matched.error();
    auto changed = tx->users().setDisplayName(before.value().id, before.value().revision, std::move(command.displayName), clock_.now());
    if (!changed) return changed.error();
    if (changed.value().revision != before.value().revision) {
        if (auto audited = tx->identityAudit().append(
                { context.requestId, clock_.now(), DisplayNameChanged{ before.value().id } });
            !audited)
            return audited.error();
    }
    if (auto valid = recheck(*tx, context, clock_, actor.value()); !valid) return valid.error();
    if (auto committed = tx->commit(); !committed) return committed.error();
    return std::move(changed).value();
}
Result<AdminUserView> AccountService::execute(const RequestContext& context, GetUserCommand command) {
    auto opened = store_.beginRead();
    if (!opened) return opened.error();
    auto& read = opened.value();
    if (!read) return ErrorCode::InternalError;
    auto actor = authorize(read->authorization(), context, clock_, true);
    if (!actor) return actor.error();
    return adminView(read->users(), read->spaces(), command.id);
}
Result<AdminUserView> AccountService::execute(const RequestContext& context, SetUserEnabledCommand command, const Principal* batchActor) {
    auto opened = store_.beginWrite();
    if (!opened) return opened.error();
    auto tx = std::move(opened).value();
    if (!tx) return ErrorCode::InternalError;
    auto actor = authorize(tx->authorization(), context, clock_, true, batchActor);
    if (!actor) return actor.error();
    auto before = adminView(tx->users(), tx->spaces(), command.id);
    if (!before) return before.error();
    if (auto matched = match(command.expected, before.value().user); !matched) return matched.error();
    auto changed = tx->users().setEnabled(command.id, before.value().user.revision, command.enabled, clock_.now());
    if (!changed) return changed.error();
    if (changed.value().revision != before.value().user.revision) {
        if (!command.enabled) {
            // 禁用和上传取消意图共享同一个事务；缺少能力时拒绝整个写入。
            auto* transfer = dynamic_cast<TransferTransaction*>(tx.get());
            if (!transfer) return ErrorCode::InternalError;
            auto* rows = dynamic_cast<UploadCapacityRepository*>(&transfer->uploads());
            if (!rows) return ErrorCode::InternalError;
            auto cancelled = rows->markUserCancellation(command.id);
            if (!cancelled) return cancelled.error();
            auto revoked = tx->sessions().revokeAll(command.id, clock_.now());
            if (!revoked) return revoked.error();
        }
        IdentityAction event = command.enabled ? IdentityAction{ UserEnabled{ actor.value().userId, command.id } }
                                               : IdentityAction{ UserDisabled{ actor.value().userId, command.id } };
        if (auto audited = tx->identityAudit().append({ context.requestId, clock_.now(), event }); !audited) return audited.error();
    }
    if (auto valid = recheck(*tx, context, clock_, actor.value()); !valid) return valid.error();
    if (auto committed = tx->commit(); !committed) return committed.error();
    return AdminUserView{ std::move(changed).value(), before.value().privateSpaceId };
}
Result<ManagedQuota> AccountService::execute(const RequestContext& context, GetQuotaCommand command) {
    auto opened = store_.beginRead();
    if (!opened) return opened.error();
    auto& read = opened.value();
    if (!read) return ErrorCode::InternalError;
    auto actor = authorize(read->authorization(), context, clock_, true);
    if (!actor) return actor.error();
    return quota(read->users(), read->spaces(), read->quotas(), command.scope);
}
Result<ManagedQuota> AccountService::execute(const RequestContext& context, SetQuotaLimitCommand command) {
    auto opened = store_.beginWrite();
    if (!opened) return opened.error();
    auto tx = std::move(opened).value();
    if (!tx) return ErrorCode::InternalError;
    auto actor = authorize(tx->authorization(), context, clock_, true);
    if (!actor) return actor.error();
    auto before = quota(tx->users(), tx->spaces(), tx->quotas(), command.scope);
    if (!before) return before.error();
    auto expected = std::get_if<QuotaCondition>(&command.expected);
    if (!expected || !(expected->scope == command.scope) || expected->revision != before.value().quota.revision)
        return ErrorCode::PreconditionFailed;
    auto changed = tx->quotas().setLimit(command.scope, expected->revision, command.limit);
    if (!changed) return changed.error();
    if (changed.value().revision != before.value().quota.revision) {
        if (auto audited = tx->identityAudit().append(
                { context.requestId, clock_.now(), QuotaChanged{ actor.value().userId, command.scope } });
            !audited)
            return audited.error();
    }
    if (auto valid = recheck(*tx, context, clock_, actor.value()); !valid) return valid.error();
    if (auto committed = tx->commit(); !committed) return committed.error();
    return ManagedQuota{ command.scope, changed.value() };
}
Result<PasswordChangePreparation> AccountService::preparePasswordChange(const RequestContext& context, const AccountCondition& expected) {
    auto opened = store_.beginRead();
    if (!opened) return opened.error();
    auto& read = opened.value();
    if (!read) return ErrorCode::InternalError;
    auto actor = authorize(read->authorization(), context, clock_);
    if (!actor) return actor.error();
    auto user = profile(read->users(), actor.value().userId, ErrorCode::IntegrityError);
    if (!user) return user.error();
    if (auto matched = match(expected, user.value()); !matched) return matched.error();
    auto password = read->users().findPasswordById(user.value().id);
    if (!password) return password.error();
    if (!password.value()) return ErrorCode::IntegrityError;
    return PasswordChangePreparation{ std::move(user.value().login), std::move(*password.value()) };
}
Result<void> AccountService::completePasswordChange(const RequestContext& context, const AccountCondition& expected,
                                                    const PasswordChangePreparation& prepared, std::optional<EncodedPasswordHash> hash) {
    auto opened = store_.beginWrite();
    if (!opened) return opened.error();
    auto tx = std::move(opened).value();
    if (!tx) return ErrorCode::InternalError;
    auto actor = authorize(tx->authorization(), context, clock_);
    if (!actor) return actor.error();
    if (actor.value().userId != prepared.password.userId || actor.value().authEpoch != prepared.password.authEpoch)
        return ErrorCode::Unauthenticated;
    auto user = profile(tx->users(), actor.value().userId, ErrorCode::IntegrityError);
    if (!user) return user.error();
    if (auto matched = match(expected, user.value()); !matched) return matched.error();
    auto current = tx->users().findPasswordById(actor.value().userId);
    if (!current) return current.error();
    if (!current.value()) return ErrorCode::IntegrityError;
    const auto& prior = prepared.password;
    if (!current.value()->enabled || current.value()->passwordVersion != prior.passwordVersion ||
        current.value()->authEpoch != prior.authEpoch || current.value()->userRevision != prior.userRevision)
        return ErrorCode::PreconditionFailed;
    if (!hash) return ErrorCode::Forbidden;
    // 最后一次调用方认证必须早于本操作递增 epoch 和撤销自身 Session。
    if (auto valid = recheck(*tx, context, clock_, actor.value()); !valid) return valid.error();
    auto changed = tx->users().replacePassword(actor.value().userId,
                                               { prior.passwordVersion, prior.authEpoch, prior.userRevision }, *hash, clock_.now());
    if (!changed) return changed.error();
    auto revoked = tx->sessions().revokeAll(actor.value().userId, clock_.now());
    if (!revoked) return revoked.error();
    if (auto audited =
            tx->identityAudit().append({ context.requestId, clock_.now(), PasswordChanged{ actor.value().userId } });
        !audited)
        return audited.error();
    return tx->commit();
}
Result<AccountDeletionStatus> AccountService::execute(const RequestContext& context, GetAccountDeletion command) {
    auto* store = dynamic_cast<AccountDeletionStore*>(&store_);
    if (!store) return ErrorCode::InternalError;
    auto view = store->beginDeletionRead();
    if (!view) return view.error();
    auto actor = authorize(view.value()->authorization(), context, clock_, true);
    if (!actor) return actor.error();
    auto task = view.value()->deletions().findTask(command.target);
    if (!task) return task.error();
    if (!task.value()) return ErrorCode::NotFound;
    return task.value()->status;
}

Result<PasswordChangePreparation> AccountService::prepareDeletion(const RequestContext& context, const RequestAccountDeletion& command) {
    auto* store = dynamic_cast<AccountDeletionStore*>(&store_);
    if (!store) return ErrorCode::InternalError;
    auto view = store->beginDeletionRead();
    if (!view) return view.error();
    auto& r = *view.value();
    auto actor = authorize(r.authorization(), context, clock_);
    if (!actor) return actor.error();
    auto target = deletionTarget(r, actor.value(), command.scope, command.expected);
    if (!target) return target.error();
    return passwordPreparation(r.users(), actor.value());
}

Result<AccountDeletionStatus> AccountService::completeDeletion(const RequestContext& context, const RequestAccountDeletion& command,
                                                               const PasswordChangePreparation& prepared, bool verified) {
    auto* store = dynamic_cast<AccountDeletionStore*>(&store_);
    if (!store) return ErrorCode::InternalError;
    auto opened = store->beginDeletionWrite();
    if (!opened) return opened.error();
    auto& tx = *opened.value();
    auto actor = authorize(tx.authorization(), context, clock_);
    if (!actor) return actor.error();
    const auto& prior = prepared.password;
    if (actor.value().userId != prior.userId || actor.value().authEpoch != prior.authEpoch) return ErrorCode::Unauthenticated;
    auto target = deletionTarget(tx, actor.value(), command.scope, command.expected);
    if (!target) return target.error();
    auto current = tx.users().findPasswordById(prior.userId);
    if (!current) return current.error();
    if (!current.value() || !current.value()->enabled || current.value()->passwordVersion != prior.passwordVersion ||
        current.value()->userRevision != prior.userRevision) return ErrorCode::PreconditionFailed;
    if (!verified) return ErrorCode::Forbidden;
    auto valid = recheck(tx, context, clock_, actor.value());
    if (!valid) return valid.error();
    return acceptDeletion(tx, context, actor.value(), target.value(), clock_.now());
}
Result<Principal> AccountService::batchAdministrator(const RequestContext& context) {
    auto read = store_.beginRead();
    if (!read) return read.error();
    return authorize(read.value()->authorization(), context, clock_, true);
}

Result<PasswordChangePreparation> AccountService::prepareBatchDeletion(const RequestContext& context) {
    auto read = store_.beginRead();
    if (!read) return read.error();
    auto actor = authorize(read.value()->authorization(), context, clock_, true);
    if (!actor) return actor.error();
    return passwordPreparation(read.value()->users(), actor.value());
}

Result<VerifiedDeletionAdministrator> VerifiedDeletionAdministrator::verify(PasswordHasher& hasher, const PasswordInput& password,
                                                                            const PasswordSnapshot& snapshot) {
    auto checked = hasher.verify(password, snapshot.encodedHash);
    if (!checked) return checked.error();
    if (!checked.value()) return ErrorCode::Forbidden;
    return VerifiedDeletionAdministrator(snapshot);
}

Result<AccountDeletionStatus> AccountService::completeBatchDeletion(const RequestContext& context,
                                                                    const ConditionalTarget<UserId, AccountCondition>& item, const VerifiedDeletionAdministrator& verified) {
    auto* store = dynamic_cast<AccountDeletionStore*>(&store_);
    if (!store) return ErrorCode::InternalError;
    auto opened = store->beginDeletionWrite();
    if (!opened) return opened.error();
    auto& tx = *opened.value();
    const auto& prior = verified.expected;
    Principal expected{ verified.userId, UserRole::Administrator, prior.authEpoch };
    auto valid = recheck(tx, context, clock_, expected);
    if (!valid) return valid.error();
    // 批次只复用密码验证的计算结果。管理员可能在两项之间改密或被禁用，
    // 因此必须在每个目标的事务中重读验密时的版本。
    auto current = tx.users().findPasswordById(verified.userId);
    if (!current) return current.error();
    if (!current.value() || !current.value()->enabled || current.value()->passwordVersion != prior.passwordVersion ||
        current.value()->userRevision != prior.userRevision || current.value()->authEpoch != prior.authEpoch)
        return ErrorCode::Unauthenticated;
    auto target = deletionTarget(tx, expected, DeleteManagedAccount{ item.id }, item.expected);
    if (!target) return target.error();
    valid = recheck(tx, context, clock_, expected);
    if (!valid) return valid.error();
    return acceptDeletion(tx, context, expected, target.value(), clock_.now());
}

Result<BoundDeletionPage> AccountService::execute(const RequestContext& context, ListDeletions command) {
    auto* store = dynamic_cast<DeletionListingStore*>(&store_);
    if (!store) return ErrorCode::InternalError;
    auto opened = store->beginDeletionListingRead();
    if (!opened) return opened.error();
    auto& view = *opened.value();
    auto actor = authorize(view.authorization(), context, clock_, true);
    if (!actor) return actor.error();
    auto settings = view.settings().get();
    if (!settings) return settings.error();
    if (!settings.value()) return ErrorCode::IntegrityError;
    auto instance = settings.value()->instanceId;
    auto after = deletionListAfter(command, instance, actor.value().userId);
    if (!after) return after.error();
    auto page = view.listDeletions({ actor.value(), command.state, command.size, after.value(), {} });
    if (!page) return page.error();
    BoundDeletionPage result{ std::move(page.value().items), {} };
    if (page.value().next)
        result.next = DeletionListCursor{ instance, actor.value().userId, command.state, command.size, *page.value().next };
    return result;
}
}  // namespace anof
