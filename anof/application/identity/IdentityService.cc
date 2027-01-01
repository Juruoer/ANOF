#include <anof/application/identity/IdentityService.h>
#include <anof/application/identity/InviteBinding.h>
#include <anof/application/ports/HistoryDeletion.h>
#include <anof/application/ports/SessionManagementRepository.h>
#include <anof/domain/drive/DirectoryPolicy.h>
#include <anof/domain/identity/LoginPolicy.h>

#include <limits>

namespace anof {
namespace {
/// 将受限的有效秒数换算为过期时刻，拒绝超出持久时间范围的结果。
Result<UtcTime> later(UtcTime now, std::int64_t seconds) {
    const auto delta = seconds * 1000000;  // 调用者只传至多30天，乘法不会溢出。
    if (now.time_since_epoch().count() > std::numeric_limits<std::int64_t>::max() - delta) return ErrorCode::IntegrityError;
    return UtcTime{ std::chrono::microseconds{ now.time_since_epoch().count() + delta } };
}

/// 检查当前会话，批次提供原操作者时还须核对账户、代次和角色。
Result<Principal> authorize(AuthorizationReader& reader, const RequestContext& context, Clock& clock, bool admin = false, const Principal* expected = nullptr) {
    auto user = reader.requireActiveSession(context.credential, clock.now());
    if (!user) return user.error();
    if (expected && (user.value().userId != expected->userId || user.value().authEpoch != expected->authEpoch ||
                     user.value().role != expected->role)) return ErrorCode::Unauthenticated;
    if (admin && user.value().role != UserRole::Administrator) return ErrorCode::Forbidden;
    return user;
}

/// 在同一个写事务结束前复核最初的身份，不能用另一个有效会话代替。
Result<void> recheck(MetadataTransaction& tx, const RequestContext& context, Clock& clock, const Principal& initial) {
    auto user = authorize(tx.authorization(), context, clock);
    if (!user) return user.error();
    if (user.value().userId != initial.userId || user.value().authEpoch != initial.authEpoch || user.value().role != initial.role)
        return ErrorCode::Unauthenticated;
    return {};
}

/// 同时核对空间归属和从根到节点的活动路径，避免通过旧标识访问已回收内容。
Result<NodeDetails> visibleNode(MetadataReadSnapshot& snapshot, const Principal& principal, NodeId id) {
    auto node = snapshot.nodes().find(id);
    if (!node) return node.error();
    if (!node.value()) return ErrorCode::NotFound;
    auto space = snapshot.spaces().find(node.value()->metadata.spaceId);
    if (!space) return space.error();
    if (!space.value()) return ErrorCode::IntegrityError;
    // 读与创建具有相同的空间可见性；管理员也不能访问他人的私有空间。
    if (auto visible = requireCreatePermission(principal, *space.value()); !visible) return visible.error();
    const auto pathTarget = std::holds_alternative<DirectoryContent>(node.value()->content) ? std::optional<NodeId>{ id } : node.value()->metadata.parentId;
    if (!pathTarget) return ErrorCode::IntegrityError;
    auto path = snapshot.nodes().findActiveDirectoryPath(space.value()->id, *pathTarget);
    if (!path) return path.error();
    // 读取允许最大深度目录；不能复用创建策略的“还需容纳下一层”检查。
    if (path.value().empty() || path.value().front().id != space.value()->rootNodeId || path.value().back().id != *pathTarget)
        return ErrorCode::IntegrityError;
    return std::move(*node.value());
}
}  // namespace
Result<std::optional<PasswordSnapshot>> IdentityService::prepareLogin(const LoginName& login) {
    auto opened = store_.beginRead();
    if (!opened) return opened.error();
    if (!opened.value()) return ErrorCode::InternalError;
    return opened.value()->users().findPassword(login);
}
Result<LoginResult> IdentityService::completeLogin(RequestId request, const LoginCommand& command,
                                                   const std::optional<PasswordSnapshot>& snapshot, bool verified) {
    if (command.mode != CredentialMode::Bearer && command.mode != CredentialMode::Cookie) return ErrorCode::InvalidArgument;
    if (!verified || !snapshot) return ErrorCode::InvalidCredentials;
    // 禁用账户也要复核验密期间的变化，无需准备会话凭据。
    // 密码计算期间账户可能被重新启用或重建。只有原快照仍匹配时，才能告知调用者账户已禁用。
    if (!snapshot->enabled) {
        auto read = store_.beginRead();
        if (!read) return read.error();
        if (!read.value()) return ErrorCode::InternalError;
        auto current = read.value()->users().findPasswordById(snapshot->userId);
        if (!current) return current.error();
        auto checked = checkLoginCredentials(verified, &*snapshot, current.value() ? &*current.value() : nullptr);
        return checked ? ErrorCode::InternalError : checked.error().code;
    }
    // 随机源不在事务内执行；明文只在确定提交之后释放给调用者。
    auto token = issuer_.issueSession();
    if (!token) return token.error();
    auto opened = store_.beginWrite();
    if (!opened) return opened.error();
    auto tx = std::move(opened).value();
    if (!tx) return ErrorCode::InternalError;
    auto current = tx->users().findPasswordById(snapshot->userId);
    if (!current) return current.error();
    auto checked = checkLoginCredentials(verified, &*snapshot, current.value() ? &*current.value() : nullptr);
    if (!checked) return checked.error();
    auto user = tx->users().find(snapshot->userId);
    if (!user) return user.error();
    if (!user.value()) return ErrorCode::IntegrityError;
    const auto now = clock_.now();
    auto expiry = sessions_.expiresAt(now);
    if (!expiry) return expiry.error();
    // 同一账户的并发登录可能同时完成验密。把名额检查和会话插入放在同一写事务内，
    // 否则两次登录都可能拿到最后一个名额。
    auto count = tx->sessions().countActive(snapshot->userId, now);
    if (!count) return count.error();
    if (count.value().value() >= sessions_.maxActivePerUser.value()) return ErrorCode::SessionLimitReached;
    if (auto inserted = tx->sessions().insert(
            { token.value().digest, snapshot->userId, snapshot->authEpoch, command.mode, now, expiry.value() });
        !inserted)
        return inserted.error();
    if (auto audited = tx->identityAudit().append({ request, now, SessionCreated{ snapshot->userId } }); !audited) return audited.error();
    LoginResult result{ std::move(token.value().text), expiry.value(), std::move(*user.value()) };
    if (auto committed = tx->commit(); !committed) return committed.error();
    return result;
}
Result<UserProfile> IdentityService::registerUser(RequestId request, const RegisterCommand& command, EncodedPasswordHash hash) {
    auto userId = ids_.nextUser();
    auto spaceId = ids_.nextSpace();
    auto rootId = ids_.nextNode();
    if (!userId) return userId.error();
    if (!spaceId) return spaceId.error();
    if (!rootId) return rootId.error();
    auto digest = invites_.digest(command.invite);
    if (!digest) return digest.error();
    auto opened = store_.beginWrite();
    if (!opened) return opened.error();
    auto tx = std::move(opened).value();
    if (!tx) return ErrorCode::InternalError;
    auto settings = tx->settings().get();
    if (!settings) return settings.error();
    if (!settings.value()) return ErrorCode::IntegrityError;
    auto count = tx->users().countUsers();
    if (!count) return count.error();
    if (count.value().value() >= settings.value()->maxUsers.value()) return ErrorCode::UserLimitReached;
    const auto now = clock_.now();
    // 邀请码消耗与开户、空间和额度共用一次提交。后续任一步失败都不能单独消耗名额。
    auto invite = tx->invites().consume(digest.value(), now);
    if (!invite) return invite.error();
    if (auto counted = tx->nodeAccounting().chargeUsed(NodeCount::from(1).value()); !counted) return counted.error();
    NewUser user{ { userId.value(), command.login, command.displayName, UserRole::Member, true, AuthEpoch{}, Revision{}, now, now },
                  std::move(hash),
                  PasswordVersion{} };
    if (auto inserted = tx->users().insert(user); !inserted) return inserted.error();
    if (auto inserted = tx->spaces().insert({ spaceId.value(), SpaceKind::Private, userId.value(), rootId.value() }); !inserted) return inserted.error();
    if (auto inserted = tx->nodes().insertRoot({ rootId.value(), spaceId.value(), userId.value(), now }); !inserted) return inserted.error();
    QuotaSnapshot privateQuota{ { settings.value()->defaultPrivate, { ByteCount{}, NodeCount::from(1).value() }, {} }, Revision{} };
    if (auto inserted = tx->quotas().insert(SpaceQuota{ spaceId.value() }, privateQuota); !inserted) return inserted.error();
    auto spaces = tx->spaces().listAccessible(userId.value());
    if (!spaces) return spaces.error();
    bool publicFound = false;
    for (const auto& space : spaces.value())
        if (space.kind == SpaceKind::Public) {
            if (publicFound) return ErrorCode::IntegrityError;
            publicFound = true;
            QuotaSnapshot contribution{ { settings.value()->defaultContribution, {}, {} }, Revision{} };
            if (auto inserted = tx->quotas().insert(PublicContributionQuota{ space.id, userId.value() }, contribution); !inserted) return inserted.error();
        }
    if (!publicFound) return ErrorCode::IntegrityError;
    const auto checkedAt = clock_.now();
    if (checkedAt >= invite.value().expiresAt) return ErrorCode::InviteUnavailable;
    if (auto audited = tx->identityAudit().append({ request, checkedAt, UserRegistered{ userId.value(), invite.value().id } }); !audited) return audited.error();
    UserProfile result = std::move(user.profile);
    if (auto committed = tx->commit(); !committed) return committed.error();
    return result;
}
Result<ActiveSessionList> IdentityService::execute(const RequestContext& context, ListSessionsCommand) {
    auto read = store_.beginRead();
    if (!read) return read.error();
    if (!read.value()) return ErrorCode::InternalError;
    const auto now = clock_.now();
    auto user = read.value()->authorization().requireActiveSession(context.credential, now);
    if (!user) return user.error();
    auto* repo = dynamic_cast<SessionManagementReader*>(&read.value()->sessions());
    if (!repo) return ErrorCode::InternalError;
    auto items = repo->listActive(user.value().userId, context.credential, now);
    if (!items) return items.error();
    return ActiveSessionList{ std::move(items).value(), sessions_.maxActivePerUser };
}

Result<void> IdentityService::execute(const RequestContext& context, RevokeSessionCommand command) {
    return revoke(context, command.target);
}

Result<void> IdentityService::execute(const RequestContext& context, RevokeOtherSessionsCommand) {
    return revoke(context, std::nullopt);
}

Result<void> IdentityService::revoke(const RequestContext& context, std::optional<SessionId> target) {
    auto opened = store_.beginWrite();
    if (!opened) return opened.error();
    auto tx = std::move(opened).value();
    if (!tx) return ErrorCode::InternalError;
    const auto now = clock_.now();
    auto user = tx->authorization().requireActiveSession(context.credential, now);
    if (!user) return user.error();
    const auto owner = user.value().userId;
    auto* repo = dynamic_cast<SessionManagementRepository*>(&tx->sessions());
    if (!repo) return ErrorCode::InternalError;
    if (target) {
        auto changed = repo->revokeOther(owner, context.credential, *target, now);
        if (!changed) return changed.error();
    } else {
        // 在写锁内选择目标，避免用旧列表覆盖同时发生的登录。
        auto count = repo->revokeOthers(owner, context.credential, now);
        if (!count) return count.error();
        if (!count.value().value()) return tx->commit();
    }
    auto audit = tx->identityAudit().append({ context.requestId, now, SessionRevoked{ owner } });
    if (!audit) return audit.error();
    return tx->commit();
}

Result<void> IdentityService::cleanupSessions() {
    auto opened = store_.beginWrite();
    if (!opened) return opened.error();
    auto tx = std::move(opened).value();
    if (!tx) return ErrorCode::InternalError;
    auto cleaned = tx->sessions().eraseInactive(clock_.now(), PageSize::from(200).value());
    if (!cleaned) return cleaned.error();
    return tx->commit();
}
Result<void> IdentityService::execute(const RequestContext& context, LogoutCommand) {
    auto opened = store_.beginWrite();
    if (!opened) return opened.error();
    auto tx = std::move(opened).value();
    if (!tx) return ErrorCode::InternalError;
    auto user = authorize(tx->authorization(), context, clock_);
    if (!user) return user.error();
    if (auto valid = recheck(*tx, context, clock_, user.value()); !valid) return valid.error();
    auto changed = tx->sessions().revoke(context.credential, user.value().userId, clock_.now());
    if (!changed) return changed.error();
    if (changed.value()) {
        if (auto audited = tx->identityAudit().append({ context.requestId, clock_.now(), SessionRevoked{ user.value().userId } }); !audited) return audited.error();
    }
    return tx->commit();
}
Result<CurrentUserView> IdentityService::execute(const RequestContext& context, GetMeCommand) {
    auto opened = store_.beginRead();
    if (!opened) return opened.error();
    auto& snapshot = opened.value();
    if (!snapshot) return ErrorCode::InternalError;
    auto user = authorize(snapshot->authorization(), context, clock_);
    if (!user) return user.error();
    auto profile = snapshot->users().find(user.value().userId);
    if (!profile) return profile.error();
    if (!profile.value()) return ErrorCode::IntegrityError;
    auto settings = snapshot->settings().get();
    if (!settings) return settings.error();
    if (!settings.value()) return ErrorCode::IntegrityError;
    return CurrentUserView{ std::move(*profile.value()), settings.value()->instanceId };
}
Result<CreatedInvite> IdentityService::execute(const RequestContext& context, CreateInviteCommand command) {
    if (!protection_) return ErrorCode::InternalError;
    auto id = ids_.nextInvite();
    if (!id) return id.error();
    auto token = issuer_.issueInvite();
    if (!token) return token.error();
    auto sealed = protection_->seal(id.value(), token.value().text, token.value().digest);
    if (!sealed) return sealed.error();
    auto opened = store_.beginWrite();
    if (!opened) return opened.error();
    auto tx = std::move(opened).value();
    if (!tx) return ErrorCode::InternalError;
    auto user = authorize(tx->authorization(), context, clock_, true);
    if (!user) return user.error();
    auto binding = readInviteBinding(*tx);
    if (!binding) return binding.error();
    if (!binding.value().matches(*protection_)) return ErrorCode::IntegrityError;
    const auto now = clock_.now();
    auto expiry = later(now, command.validFor.value());
    if (!expiry) return expiry.error();
    InviteInfo info{ id.value(), user.value().userId, now, expiry.value(), command.maxUses, InviteUseCount{}, std::nullopt };
    if (auto inserted = tx->invites().insert({ info, token.value().digest, sealed.value() }); !inserted) return inserted.error();
    if (auto valid = recheck(*tx, context, clock_, user.value()); !valid) return valid.error();
    if (auto audited = tx->identityAudit().append(
            { context.requestId, clock_.now(), InviteCreated{ user.value().userId, id.value() } });
        !audited)
        return audited.error();
    CreatedInvite result{ info, std::move(token.value().text) };
    if (auto committed = tx->commit(); !committed) return committed.error();
    return result;
}
namespace {
/// 核对密钥所属实例和邀请是否仍在册，已删除的记录不能用于回看。
template <class View>
Result<InviteHistoryRecord> visibleInvite(View& view, InviteId id, const InviteProtection& protection) {
    auto binding = readInviteBinding(view);
    if (!binding) return binding.error();
    if (!binding.value().matches(protection)) return ErrorCode::IntegrityError;
    auto* reader = dynamic_cast<InviteHistoryReader*>(&view.invites());
    if (!reader) return ErrorCode::InternalError;
    auto row = reader->history(id);
    if (!row) return row.error();
    if (!row.value()) return ErrorCode::NotFound;
    if (row.value()->info.id != id) return ErrorCode::IntegrityError;
    return *row.value();
}
}  // namespace

Result<RevealedInvite> IdentityService::execute(const RequestContext& context, RevealInviteCommand command) {
    if (!protection_) return ErrorCode::InternalError;
    auto read = store_.beginRead();
    if (!read) return read.error();
    if (!read.value()) return ErrorCode::InternalError;
    auto actor = authorize(read.value()->authorization(), context, clock_, true);
    if (!actor) return actor.error();
    auto before = visibleInvite(*read.value(), command.id, *protection_);
    if (!before) return before.error();
    read.value().reset();

    const auto& sealed = before.value().sealed;
    auto token = protection_->open(command.id, sealed, before.value().digest);
    if (!token) return token.error();

    // 使用次数和撤销时间可以变化。只交付最终授权事务中仍可见的同一份邀请码。
    auto opened = store_.beginWrite();
    if (!opened) return opened.error();
    auto tx = std::move(opened).value();
    if (!tx) return ErrorCode::InternalError;
    auto user = authorize(tx->authorization(), context, clock_, true, &actor.value());
    if (!user) return user.error();
    auto latest = visibleInvite(*tx, command.id, *protection_);
    if (!latest) return latest.error();
    if (!(latest.value().digest == before.value().digest) ||
        latest.value().sealed.bytes() != sealed.bytes())
        return ErrorCode::IntegrityError;
    auto* history = dynamic_cast<InviteHistoryRepository*>(&tx->invites());
    if (!history) return ErrorCode::InternalError;
    auto audit = history->appendAccess({ context.requestId, clock_.now(), user.value().userId, command.id });
    if (!audit) return audit.error();
    if (auto valid = recheck(*tx, context, clock_, actor.value()); !valid) return valid.error();
    if (auto committed = tx->commit(); !committed) return committed.error();
    return RevealedInvite{ latest.value().info, std::move(token).value() };
}

Result<void> IdentityService::execute(const RequestContext& context, DeleteInviteCommand command, const Principal* batchActor) {
    auto opened = store_.beginWrite();
    if (!opened) return opened.error();
    auto& tx = opened.value();
    if (!tx) return ErrorCode::InternalError;
    auto user = authorize(tx->authorization(), context, clock_, true, batchActor);
    if (!user) return user.error();
    auto* history = dynamic_cast<InviteDeletionRepository*>(&tx->invites());
    if (!history) return ErrorCode::InternalError;
    // 仓储同时删除凭据并追加一次审计，不需要先撤销。
    auto deleted = history->deleteInvite(user.value().userId, command.id, context.requestId, clock_.now());
    if (!deleted) return deleted.error();
    if (auto valid = recheck(*tx, context, clock_, user.value()); !valid) return valid.error();
    return tx->commit();
}

Result<void> IdentityService::execute(const RequestContext& context, RevokeInviteCommand command, const Principal* batchActor) {
    auto opened = store_.beginWrite();
    if (!opened) return opened.error();
    auto tx = std::move(opened).value();
    if (!tx) return ErrorCode::InternalError;
    auto user = authorize(tx->authorization(), context, clock_, true, batchActor);
    if (!user) return user.error();
    auto changed = tx->invites().revoke(command.id, clock_.now());
    if (!changed) return changed.error();
    if (auto valid = recheck(*tx, context, clock_, user.value()); !valid) return valid.error();
    if (changed.value()) {
        if (auto audited = tx->identityAudit().append(
                { context.requestId, clock_.now(), InviteRevoked{ user.value().userId, command.id } });
            !audited)
            return audited.error();
    }
    return tx->commit();
}
Result<std::vector<SpaceView>> IdentityService::execute(const RequestContext& context, ListSpacesCommand) {
    auto opened = store_.beginRead();
    if (!opened) return opened.error();
    auto& snapshot = opened.value();
    if (!snapshot) return ErrorCode::InternalError;
    auto user = authorize(snapshot->authorization(), context, clock_);
    if (!user) return user.error();
    auto spaces = snapshot->spaces().listAccessible(user.value().userId);
    if (!spaces) return spaces.error();
    std::vector<SpaceView> result;
    for (auto& space : spaces.value()) {
        auto quota = snapshot->quotas().get(SpaceQuota{ space.id });
        if (!quota) return quota.error();
        std::optional<QuotaSnapshot> contribution;
        if (space.kind == SpaceKind::Public) {
            auto found = snapshot->quotas().get(PublicContributionQuota{ space.id, user.value().userId });
            if (!found) return found.error();
            contribution = found.value();
        }
        result.push_back({ std::move(space), quota.value(), contribution });
    }
    return result;
}
Result<NodeDetails> IdentityService::execute(const RequestContext& context, GetNodeCommand command) {
    auto opened = store_.beginRead();
    if (!opened) return opened.error();
    if (!opened.value()) return ErrorCode::InternalError;
    auto user = authorize(opened.value()->authorization(), context, clock_);
    if (!user) return user.error();
    return visibleNode(*opened.value(), user.value(), command.id);
}
}  // namespace anof
