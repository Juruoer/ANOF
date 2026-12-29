#include <anof/infrastructure/persistence/sqlite/SqliteAccountDeletionRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteBlobRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteIdentitySql.h>
#include <anof/infrastructure/persistence/sqlite/SqliteNodeAccountingRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteQueryBudget.h>
#include <anof/infrastructure/persistence/sqlite/SqliteQuotaRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteSpaceRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTrashRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTreeRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteUploadRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteValue.h>

#include <algorithm>
#include <set>

namespace anof::infrastructure::sqlite {
namespace {
using detail::query;
using detail::write;
/// 读取单个真假判断，语句失败须阻止当前事务提交。
Result<bool> truth(SqliteTransactionContext& c, std::string_view sql, UserId id) {
    auto q = query(c, sql, { id.toString() });
    if (!q) return q.error();
    auto r = q.value()->step();
    if (!r) return c.fail(r.error());
    if (!r.value()) return c.fail(ErrorCode::IntegrityError);
    auto b = readBoolean(*q.value(), 0);
    if (!b) return c.fail(b.error());
    return b;
}
/// 按状态、阶段与原因还原任务，拒绝相互矛盾的字段。
Result<AccountDeletionTask> task(SqliteStatement& q) {
    auto user = readId<UserId>(q, 0);
    auto actor = readId<UserId>(q, 1);
    auto request = readId<RequestId>(q, 2);
    auto accepted = readTime(q, 3);
    auto updated = readTime(q, 4);
    auto state = q.integer(5);
    auto phase = q.integer(6);
    auto reasonNull = q.isNull(7);
    auto rev = readQuantity<Revision>(q, 8);
    if (!user || !actor || !request || !accepted || !updated || !state || !phase || !reasonNull || !rev ||
        updated.value() < accepted.value())
        return ErrorCode::IntegrityError;
    DeletionProgress progress = CompletedDeletion{};
    if (state.value() == 2) {
        if (phase.value() != 3 || !reasonNull.value()) return ErrorCode::IntegrityError;
    } else {
        if (phase.value() < 0 || phase.value() > 2) return ErrorCode::IntegrityError;
        auto p = static_cast<DeletionPhase>(phase.value());
        if (state.value() == 0 && reasonNull.value())
            progress = ProcessingDeletion{ p };
        else if (state.value() == 1 && !reasonNull.value()) {
            auto reason = q.integer(7);
            if (!reason || reason.value() < 0 || reason.value() > 1) return ErrorCode::IntegrityError;
            progress = BlockedDeletion{ p, static_cast<DeletionBlockReason>(reason.value()) };
        } else
            return ErrorCode::IntegrityError;
    }
    return AccountDeletionTask{ { user.value(), progress, accepted.value(), updated.value() }, actor.value(), request.value(), rev.value() };
}
constexpr auto fields = "user_id,actor_id,request_id,accepted_at,updated_at,state,phase,reason,revision";
/// 为注销状态变化记录同一事务内的审计证据。
Result<void> audit(SqliteTransactionContext& c, const AccountDeletionTask& t, std::int64_t kind) {
    auto w =
        write(c, "INSERT INTO deletion_audit_events(user_id,actor_id,request_id,kind,occurred_at) VALUES(?1,?2,?3,?4,?5)",
              { t.status.userId.toString(), t.actor.toString(), t.request.toString(), kind,
                t.status.updatedAt.time_since_epoch().count() });
    return detail::one(c, w);
}
}  // namespace
std::string detail::deletionListingSql(bool filtered, bool after) {
    std::string select =
        "SELECT d.user_id,d.actor_id,d.request_id,d.accepted_at,d.updated_at,d.state,d.phase,d.reason,d.revision,u.login "
        "FROM account_deletions d JOIN users u ON u.id=d.user_id";
    if (filtered) select += " WHERE d.state=?2";
    std::string sql = select;
    if (after) {
        // 两个不相交的索引范围，既能跳过同一时刻的前缀，也能 seek 到更早的记录。
        select += filtered ? " AND " : " WHERE ";
        sql = select + "d.accepted_at=?3 AND d.user_id>?4 UNION ALL " + select + "d.accepted_at<?3";
    }
    return sql + " ORDER BY 4 DESC,1 ASC LIMIT ?1";
}

Result<DeletionListPage> SqliteAccountDeletionRepository::listDeletions(const DeletionListing& input) {
    if (input.actor.role != UserRole::Administrator) return context_.fail(ErrorCode::Forbidden);
    if (!validateQueryBudget(input.budget)) return context_.fail(ErrorCode::InvalidArgument);
    detail::QueryGuard guard(context_.connection(), input.budget);
    const auto sql = detail::deletionListingSql(input.state.has_value(), input.after.has_value());
    const auto limit = input.size.value() + 1;
    const auto state = static_cast<std::int64_t>(input.state.value_or(DeletionState::Processing));
    auto q =
        input.after
            ? query(context_, sql,
                    { limit, state, input.after->acceptedAt.time_since_epoch().count(), input.after->userId.toString() })
        : input.state ? query(context_, sql, { limit, state })
                      : query(context_, sql, { limit });
    if (!q) return context_.fail(guard.error(q.error()));

    DeletionListPage page;
    for (;;) {
        auto row = q.value()->step();
        if (!row) return context_.fail(guard.error(row.error()));
        if (guard.exceeded()) return context_.fail(ErrorCode::QueryLimitExceeded);
        if (!row.value()) return page;
        if (page.items.size() >= input.budget.candidates) return context_.fail(ErrorCode::QueryLimitExceeded);
        if (page.items.size() == static_cast<std::size_t>(input.size.value())) {
            const auto& last = page.items.back().status;
            page.next = DeletionPosition{ last.acceptedAt, last.userId };
            return page;
        }
        auto record = task(*q.value());
        auto missing = q.value()->isNull(9);
        if (!record || !missing || missing.value() != std::holds_alternative<CompletedDeletion>(record.value().status.progress))
            return context_.fail(ErrorCode::IntegrityError);
        std::optional<LoginName> login;
        if (!missing.value()) {
            auto text = q.value()->text(9);
            if (!text) return context_.fail(text.error());
            auto parsed = LoginName::parse(text.value());
            if (!parsed || parsed.value().value() != text.value()) return context_.fail(ErrorCode::IntegrityError);
            login = std::move(parsed).value();
        }
        page.items.push_back({ std::move(record).value().status, std::move(login) });
    }
}
Result<std::optional<AccountLifecycle>> SqliteAccountDeletionRepository::lifecycle(UserId id) {
    auto q = query(context_, "SELECT lifecycle FROM users WHERE id=?1", { id.toString() });
    if (!q) return q.error();
    auto r = q.value()->step();
    if (!r) return context_.fail(r.error());
    if (!r.value()) return std::optional<AccountLifecycle>{};
    auto n = q.value()->integer(0);
    if (!n || n.value() < 0 || n.value() > 2) return context_.fail(ErrorCode::IntegrityError);
    return std::optional<AccountLifecycle>{ static_cast<AccountLifecycle>(n.value()) };
}
Result<std::optional<AccountDeletionTask>> SqliteAccountDeletionRepository::findTask(UserId id) {
    auto q = query(context_, std::string("SELECT ") + fields + " FROM account_deletions WHERE user_id=?1", { id.toString() });
    if (!q) return q.error();
    auto r = q.value()->step();
    if (!r) return context_.fail(r.error());
    if (!r.value()) return std::optional<AccountDeletionTask>{};
    auto t = task(*q.value());
    if (!t) return context_.fail(t.error());
    return std::optional<AccountDeletionTask>{ t.value() };
}
Result<Page<AccountDeletionTask, UserId>> SqliteAccountDeletionRepository::unfinished(PageSize size, std::optional<UserId> after) {
    auto q = query(
        context_,
        std::string("SELECT ") + fields + " FROM account_deletions WHERE state<>2 AND user_id>?1 ORDER BY user_id LIMIT ?2",
        { after ? after->toString() : "", size.value() + 1 });
    if (!q) return q.error();
    Page<AccountDeletionTask, UserId> out;
    for (;;) {
        auto r = q.value()->step();
        if (!r) return context_.fail(r.error());
        if (!r.value()) break;
        if (out.items.size() == static_cast<std::size_t>(size.value())) {
            out.next = out.items.back().status.userId;
            break;
        }
        auto t = task(*q.value());
        if (!t) return context_.fail(t.error());
        out.items.push_back(t.value());
    }
    return out;
}
Result<Page<Upload, UploadId>> SqliteAccountDeletionRepository::transferResponsibilities(UserId user, PageSize size,
                                                                                         std::optional<UploadId> after) {
    auto q =
        query(context_,
              "SELECT id FROM uploads WHERE user_id=?1 AND (state<5 OR cleanup_pending=1) AND id>?2 ORDER BY id LIMIT ?3",
              { user.toString(), after ? after->toString() : "", size.value() + 1 });
    if (!q) return q.error();
    Page<Upload, UploadId> out;
    SqliteUploadRepository uploads(context_);
    for (;;) {
        auto r = q.value()->step();
        if (!r) return context_.fail(r.error());
        if (!r.value()) break;
        if (out.items.size() == static_cast<std::size_t>(size.value())) {
            out.next = out.items.back().id;
            break;
        }
        auto id = readId<UploadId>(*q.value(), 0);
        if (!id) return context_.fail(id.error());
        auto u = uploads.find(id.value());
        if (!u) return u.error();
        if (!u.value()) return context_.fail(ErrorCode::IntegrityError);
        out.items.push_back(*u.value());
    }
    return out;
}
Result<AccountDeletionTask> SqliteAccountDeletionRepository::expected(DeletionCondition c, bool blocked) {
    auto t = findTask(c.user);
    if (!t) return t.error();
    if (!t.value() || t.value()->revision != c.revision ||
        (blocked ? !std::holds_alternative<BlockedDeletion>(t.value()->status.progress)
                 : !std::holds_alternative<ProcessingDeletion>(t.value()->status.progress)))
        return context_.fail(ErrorCode::PreconditionFailed);
    auto identity = lifecycle(c.user);
    if (!identity) return identity.error();
    if (identity.value() != AccountLifecycle::Deleting) return context_.fail(ErrorCode::IntegrityError);
    return *t.value();
}
Result<AccountDeletionTask> SqliteAccountDeletionRepository::save(const AccountDeletionTask& old, DeletionProgress progress, UtcTime now) {
    auto next = advanceDeletion(old, progress, now);
    if (!next) return context_.fail(next.error());
    std::int64_t state = 2, phase = 3;
    detail::Parameter reason(nullptr);
    if (auto* p = std::get_if<ProcessingDeletion>(&progress)) {
        state = 0;
        phase = static_cast<std::int64_t>(p->phase);
    }
    if (auto* p = std::get_if<BlockedDeletion>(&progress)) {
        state = 1;
        phase = static_cast<std::int64_t>(p->phase);
        reason = detail::Parameter(static_cast<std::int64_t>(p->reason));
    }
    auto w = detail::one(
        context_,
        write(
            context_,
            "UPDATE account_deletions SET state=?1,phase=?2,reason=?3,updated_at=?4,revision=?5 WHERE user_id=?6 AND revision=?7",
            { state, phase, reason, next.value().status.updatedAt.time_since_epoch().count(), next.value().revision.value(),
              old.status.userId.toString(), old.revision.value() }));
    if (!w) return w.error();
    return next;
}
Result<AccountDeletionTask> SqliteAccountDeletionRepository::accept(const AcceptAccountDeletion& in) {
    auto l = lifecycle(in.target);
    if (!l) return l.error();
    if (!l.value()) return context_.fail(ErrorCode::NotFound);
    if (*l.value() != AccountLifecycle::Registered) return context_.fail(ErrorCode::PreconditionFailed);
    auto q = query(context_, "SELECT role,revision,auth_epoch,created_at,updated_at FROM users WHERE id=?1", { in.target.toString() });
    if (!q) return q.error();
    auto r = q.value()->step();
    if (!r || !r.value()) return context_.fail(ErrorCode::IntegrityError);
    auto role = q.value()->integer(0);
    auto rev = readQuantity<Revision>(*q.value(), 1);
    auto epoch = readQuantity<AuthEpoch>(*q.value(), 2);
    auto created = readTime(*q.value(), 3);
    auto updated = readTime(*q.value(), 4);
    if (!role || !rev || !epoch || !created || !updated) return context_.fail(ErrorCode::IntegrityError);
    if (role.value() != 0) return context_.fail(ErrorCode::Forbidden);
    if (rev.value() != in.expectedUserRevision) return context_.fail(ErrorCode::PreconditionFailed);
    auto nr = rev.value().add(1);
    auto ne = epoch.value().add(1);
    if (!nr || !ne) return context_.fail(ErrorCode::IntegrityError);
    auto at = nondecreasingEventTime(in.now, created.value(), updated.value());
    q.value().reset();
    auto w = detail::one(
        context_,
        write(context_,
              "UPDATE users SET lifecycle=1,enabled=0,auth_epoch=?1,revision=?2,updated_at=?3 WHERE id=?4 AND revision=?5",
              { ne.value().value(), nr.value().value(), at.time_since_epoch().count(), in.target.toString(),
                rev.value().value() }));
    if (!w) return w.error();
    auto sessions = write(context_, "UPDATE sessions SET revoked=1 WHERE user_id=?1", { in.target.toString() });
    if (!sessions) return sessions.error();
    AccountDeletionTask t{ { in.target, ProcessingDeletion{ DeletionPhase::Transfers }, at, at }, in.actor, in.request, {} };
    w = detail::one(context_, write(context_, "INSERT INTO account_deletions VALUES(?1,?2,?3,?4,?4,0,0,NULL,1)",
                                    { in.target.toString(), in.actor.toString(), in.request.toString(),
                                      at.time_since_epoch().count() }));
    if (!w) return w.error();
    w = audit(context_, t, 0);
    if (!w) return w.error();
    return t;
}
// 在阶段边界核对目标账户的两个额度账本。普通批次按删除结果扣账。
/// 只核对目标账户的额度与现存责任，避免遍历其他注销中的私有树。
static Result<void> verifyTargetQuotas(SqliteTransactionContext& context, UserId user) {
    auto valid = truth(context, R"SQL(SELECT
      EXISTS(SELECT 1 FROM spaces s JOIN space_quotas q ON q.space_id=s.id
        WHERE s.owner_id=?1 AND s.kind=0
        AND q.used_nodes=(SELECT count(*) FROM nodes WHERE space_id=s.id)
        AND q.used_bytes=(SELECT coalesce(sum(b.size),0) FROM nodes n JOIN blobs b ON b.id=n.blob_id WHERE n.space_id=s.id)
        AND q.reserved_nodes=(SELECT count(*) FROM uploads WHERE space_id=s.id AND state<5)
        AND q.reserved_bytes=(SELECT coalesce(sum(length),0) FROM uploads WHERE space_id=s.id AND state<5))
      AND EXISTS(SELECT 1 FROM public_contribution_quotas q WHERE q.user_id=?1
        AND q.used_nodes=(SELECT count(*) FROM nodes WHERE space_id=q.space_id AND created_by=?1)
        AND q.used_bytes=(SELECT coalesce(sum(b.size),0) FROM nodes n JOIN blobs b ON b.id=n.blob_id WHERE n.space_id=q.space_id AND n.created_by=?1)
        AND q.reserved_nodes=(SELECT count(*) FROM uploads WHERE space_id=q.space_id AND user_id=?1 AND state<5)
        AND q.reserved_bytes=(SELECT coalesce(sum(length),0) FROM uploads WHERE space_id=q.space_id AND user_id=?1 AND state<5)))SQL",
                       user);
    if (!valid) return valid.error();
    if (!valid.value()) return context.fail(ErrorCode::IntegrityError);
    return {};
}
Result<void> SqliteAccountDeletionRepository::transfersClear(UserId id) {
    auto clear = truth(context_, "SELECT NOT EXISTS(SELECT 1 FROM uploads WHERE user_id=?1 AND (state<5 OR cleanup_pending=1))", id);
    if (!clear) return clear.error();
    if (!clear.value()) return context_.fail(ErrorCode::UploadBusy);
    // 到这里已没有上传负责释放预留。剩余占用表示账目矛盾，继续等待上传无法消除它。
    auto released = truth(
        context_,
        "SELECT NOT EXISTS(SELECT 1 FROM space_quotas q JOIN spaces s ON s.id=q.space_id WHERE s.owner_id=?1 AND (q.reserved_bytes<>0 OR q.reserved_nodes<>0)) AND NOT EXISTS(SELECT 1 FROM public_contribution_quotas WHERE user_id=?1 AND (reserved_bytes<>0 OR reserved_nodes<>0))",
        id);
    if (!released) return released.error();
    if (!released.value()) return context_.fail(ErrorCode::IntegrityError);
    return {};
}
/// 核对任务仍存在，并用全实例上传及内容归属复算节点和物理预留。
static Result<void> verifyTransferReservations(SqliteTransactionContext& context, UserId user) {
    auto reservations = truth(context,
                              "SELECT EXISTS(SELECT 1 FROM account_deletions WHERE user_id=?1) "
                              "AND (SELECT reserved_bytes FROM storage_accounting WHERE singleton=1)=" +
                                  std::string("(SELECT coalesce(sum(reserved),0) FROM contents WHERE upload_id IS NOT NULL) ") +
                                  "AND (SELECT reserved_nodes FROM node_accounting WHERE singleton=1)=(SELECT count(*) FROM uploads WHERE state<5)",
                              user);
    if (!reservations) return reservations.error();
    if (!reservations.value()) return context.fail(ErrorCode::IntegrityError);
    return {};
}
Result<AccountDeletionTask> SqliteAccountDeletionRepository::finishTransfers(DeletionCondition c, UtcTime now) {
    auto t = expected(c);
    if (!t) return t.error();
    if (std::get<ProcessingDeletion>(t.value().status.progress).phase != DeletionPhase::Transfers)
        return context_.fail(ErrorCode::PreconditionFailed);
    auto ready = transfersClear(c.user);
    if (!ready) return ready.error();
    {
        // 由注销调用方分批遗忘。未完成时不得越过传输阶段，也不能在这里无界删除。
        auto forgotten = truth(context_, "SELECT NOT EXISTS(SELECT 1 FROM upload_deletions WHERE user_id=?1)", c.user);
        if (!forgotten) return forgotten.error();
        if (!forgotten.value()) return context_.fail(ErrorCode::UploadBusy);
    }
    auto accounting = verifyTargetQuotas(context_, c.user);
    if (!accounting) return context_.fail(accounting.error());
    auto reservations = verifyTransferReservations(context_, c.user);
    if (!reservations) return reservations.error();
    return save(t.value(), ProcessingDeletion{ DeletionPhase::PrivateTree }, now);
}
Result<void> SqliteAccountDeletionRepository::finalizable(UserId id) {
    auto clear = transfersClear(id);
    if (!clear) return clear;
    auto valid = truth(
        context_,
        "SELECT EXISTS(SELECT 1 FROM spaces s JOIN space_quotas q ON q.space_id=s.id JOIN nodes n ON n.id=s.root_node_id WHERE s.owner_id=?1 AND s.kind=0 AND n.space_id=s.id AND n.kind=0 AND n.parent_id IS NULL AND n.trashed=0 AND q.used_nodes=1 AND q.used_bytes=0 AND q.reserved_nodes=0 AND q.reserved_bytes=0 AND NOT EXISTS(SELECT 1 FROM nodes other WHERE other.space_id=s.id AND other.id<>s.root_node_id) AND NOT EXISTS(SELECT 1 FROM trash_entries WHERE space_id=s.id))",
        id);
    if (!valid) return valid.error();
    if (!valid.value()) return context_.fail(ErrorCode::IntegrityError);
    return {};
}
Result<AccountDeletionTask> SqliteAccountDeletionRepository::purgePrivateBatch(DeletionCondition c, UtcTime now) {
    auto t = expected(c);
    if (!t) return t.error();
    if (std::get<ProcessingDeletion>(t.value().status.progress).phase != DeletionPhase::PrivateTree)
        return context_.fail(ErrorCode::PreconditionFailed);
    auto clear = transfersClear(c.user);
    if (!clear) return clear.error();
    SqliteSpaceRepository spaces(context_);
    auto space = spaces.findPrivate(c.user);
    if (!space) return space.error();
    if (!space.value()) return context_.fail(ErrorCode::IntegrityError);
    const auto sid = space.value()->id;
    auto at = std::max(now, t.value().status.updatedAt);
    SqliteTreeRepository trees(context_);
    SqliteTrashRepository trash(context_);
    SqliteUploadRepository uploads(context_);
    SqliteQuotaRepository quotas(context_);
    SqliteNodeAccountingRepository accounting(context_);
    SqliteBlobRepository blobs(context_);
    std::vector<NodeId> ids;
    // 逻辑用量按节点累加，物理对象可能被多个节点共享。批末按对象去重并重查其他空间的引用。
    std::set<BlobId> touched;
    QuotaDelta delta{};
    // 回收站汇总必须与成员同时移除。先完整处理一条已删除子树，再在后续批次处理活动叶节点。
    auto q = query(context_, "SELECT id FROM trash_entries WHERE space_id=?1 ORDER BY id LIMIT 1", { sid.toString() });
    if (!q) return q.error();
    auto r = q.value()->step();
    if (!r) return context_.fail(r.error());
    if (r.value()) {
        auto id = readId<TrashId>(*q.value(), 0);
        if (!id) return context_.fail(id.error());
        q.value().reset();
        auto entry = trash.find(id.value());
        if (!entry) return entry.error();
        if (!entry.value()) return context_.fail(ErrorCode::IntegrityError);
        auto tree = trees.trashSubtree(id.value(), {});
        if (!tree) return tree.error();
        auto summary = summarizeTree(tree.value());
        if (!summary) return context_.fail(summary.error());
        delta = summary.value().total;
        at = std::max({ at, entry.value()->deletedAt, summary.value().latestEvent });
        for (const auto& n : tree.value().members) {
            ids.push_back(n.node.metadata.id);
            if (n.blobId) touched.insert(*n.blobId);
        }
        auto marked = uploads.markResultsDeleted(ids, at);
        if (!marked) return marked.error();
        auto w = trees.eraseMembers({ id.value(), entry.value()->revision }, tree.value());
        if (!w) return w.error();
        w = trash.erase({ id.value(), entry.value()->revision });
        if (!w) return w.error();
    } else {
        q.value().reset();
        // 每次从当前叶节点选取；删除后重新读取，不用 OFFSET，也不加载整个空间。
        for (std::size_t i = 0; i < kTreeOperationLimit; ++i) {
            auto leaf = query(
                context_,
                "SELECT n.id,n.parent_id,n.blob_id,coalesce(b.size,0),n.updated_at FROM nodes n LEFT JOIN blobs b ON b.id=n.blob_id WHERE n.space_id=?1 AND n.parent_id IS NOT NULL AND n.trashed=0 AND NOT EXISTS(SELECT 1 FROM nodes child WHERE child.parent_id=n.id) ORDER BY n.id LIMIT 1",
                { sid.toString() });
            if (!leaf) return leaf.error();
            auto row = leaf.value()->step();
            if (!row) return context_.fail(row.error());
            if (!row.value()) break;
            auto id = readId<NodeId>(*leaf.value(), 0);
            auto parent = readId<NodeId>(*leaf.value(), 1);
            auto null = leaf.value()->isNull(2);
            auto bytes = readQuantity<ByteCount>(*leaf.value(), 3);
            auto time = readTime(*leaf.value(), 4);
            if (!id || !parent || !null || !bytes || !time) return context_.fail(ErrorCode::IntegrityError);
            if (!null.value()) {
                auto b = readId<BlobId>(*leaf.value(), 2);
                if (!b) return context_.fail(b.error());
                touched.insert(b.value());
            }
            auto total = delta.bytes.add(bytes.value().value());
            auto count = delta.nodes.add(1);
            if (!total || !count) return context_.fail(ErrorCode::IntegrityError);
            delta = { total.value(), count.value() };
            at = std::max(at, time.value());
            leaf.value().reset();
            auto marked = uploads.markResultsDeleted({ id.value() }, at);
            if (!marked) return marked.error();
            auto w = detail::one(context_, write(context_, "DELETE FROM nodes WHERE id=?1", { id.value().toString() }));
            if (!w) return w.error();
            w = detail::one(
                context_,
                write(context_, "UPDATE nodes SET revision=revision+1,updated_at=max(updated_at,created_at,?1) WHERE id=?2",
                      { at.time_since_epoch().count(), parent.value().toString() }));
            if (!w) return w.error();
        }
    }
    if (delta.nodes.value()) {
        auto w = quotas.releaseUsed(SpaceQuota{ sid }, delta);
        if (!w) return w.error();
        w = accounting.releaseUsed(delta.nodes);
        if (!w) return w.error();
        for (auto id : touched) {
            auto held = blobs.hasNodeReference(id);
            if (!held) return held.error();
            if (held.value()) continue;
            auto b = blobs.record(id);
            if (!b) return b.error();
            if (!b.value()) return context_.fail(ErrorCode::IntegrityError);
            auto unreferenced = blobs.markUnreferenced(id, b.value()->revision, at);
            if (!unreferenced) return unreferenced.error();
        }
    }
    auto onlyRoot = truth(
        context_,
        "SELECT NOT EXISTS(SELECT 1 FROM spaces s JOIN nodes n ON n.space_id=s.id WHERE s.owner_id=?1 AND n.id<>s.root_node_id) AND NOT EXISTS(SELECT 1 FROM trash_entries t JOIN spaces s ON s.id=t.space_id WHERE s.owner_id=?1)",
        c.user);
    if (!onlyRoot) return onlyRoot.error();
    if (onlyRoot.value()) {
        auto valid = finalizable(c.user);
        if (!valid) return valid.error();
        return save(t.value(), ProcessingDeletion{ DeletionPhase::Finalize }, at);
    }
    if (!delta.nodes.value()) return context_.fail(ErrorCode::IntegrityError);
    return save(t.value(), ProcessingDeletion{ DeletionPhase::PrivateTree }, at);
}
Result<AccountDeletionTask> SqliteAccountDeletionRepository::finalize(DeletionCondition c, UtcTime now) {
    auto t = expected(c);
    if (!t) return t.error();
    if (std::get<ProcessingDeletion>(t.value().status.progress).phase != DeletionPhase::Finalize)
        return context_.fail(ErrorCode::PreconditionFailed);
    auto ready = finalizable(c.user);
    if (!ready) return ready.error();
    for (auto sql : { "DELETE FROM nodes WHERE id=(SELECT root_node_id FROM spaces WHERE owner_id=?1 AND kind=0)",
                      "DELETE FROM space_quotas WHERE space_id IN (SELECT id FROM spaces WHERE owner_id=?1 AND kind=0)",
                      "DELETE FROM spaces WHERE owner_id=?1 AND kind=0" }) {
        auto w = detail::one(context_, write(context_, sql, { c.user.toString() }));
        if (!w) return w.error();
    }
    SqliteNodeAccountingRepository accounting(context_);
    auto released = accounting.releaseUsed(NodeCount::from(1).value());
    if (!released) return released.error();
    auto next = save(t.value(), CompletedDeletion{}, now);
    if (!next) return next.error();
    auto w = detail::one(
        context_,
        write(
            context_,
            "UPDATE users SET lifecycle=2,login=NULL,display_name=NULL,password_hash=NULL,revision=revision+1,updated_at=max(updated_at,?1) WHERE id=?2 AND lifecycle=1",
            { next.value().status.updatedAt.time_since_epoch().count(), c.user.toString() }));
    if (!w) return w.error();
    auto sessions = write(context_, "DELETE FROM sessions WHERE user_id=?1", { c.user.toString() });
    if (!sessions) return sessions.error();
    w = audit(context_, next.value(), 1);
    if (!w) return w.error();
    return next;
}
Result<AccountDeletionTask> SqliteAccountDeletionRepository::block(DeletionCondition c, DeletionBlockReason reason, UtcTime now) {
    // 账目损坏也需要保存受阻原因，此处仅核对任务身份、阶段和版本。
    auto t = expected(c);
    if (!t) return t.error();
    return save(t.value(), BlockedDeletion{ std::get<ProcessingDeletion>(t.value().status.progress).phase, reason }, now);
}
Result<AccountDeletionTask> SqliteAccountDeletionRepository::resume(DeletionCondition c, UtcTime now) {
    auto t = expected(c, true);
    if (!t) return t.error();
    auto accounting = verifyTargetQuotas(context_, c.user);
    if (!accounting) return context_.fail(accounting.error());
    auto phase = std::get<BlockedDeletion>(t.value().status.progress).phase;
    // 恢复前重新检查原阶段的阻塞条件，不能只清掉原因标记。
    if (phase == DeletionPhase::Transfers) {
        auto reservations = verifyTransferReservations(context_, c.user);
        if (!reservations) return reservations.error();
    } else {
        auto valid = transfersClear(c.user);
        if (!valid) return valid.error();
    }
    if (phase == DeletionPhase::Finalize) {
        auto valid = finalizable(c.user);
        if (!valid) return valid.error();
    }
    return save(t.value(), ProcessingDeletion{ phase }, now);
}
}  // namespace anof::infrastructure::sqlite
