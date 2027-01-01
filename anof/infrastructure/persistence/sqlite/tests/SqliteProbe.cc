// 在独占临时库测量元数据写入、提交和候选查询。种子与根侧 RecoveryProbe 同口径。
#include <anof/infrastructure/persistence/sqlite/SqliteDriveIntegrity.h>
#include <anof/infrastructure/persistence/sqlite/SqliteMetadataReadSnapshot.h>
#include <anof/infrastructure/persistence/sqlite/SqliteMetadataTransaction.h>
#include <anof/infrastructure/persistence/sqlite/SqliteQueryBudget.h>
#include <anof/infrastructure/persistence/sqlite/SqliteSchema.h>
#include <anof/infrastructure/persistence/sqlite/tests/PlainContentFixture.h>
#include <anof/infrastructure/persistence/sqlite/tests/SqliteTestDriveBackend.h>
#include <anof/infrastructure/persistence/sqlite/tests/SqliteTestMetadataBackend.h>
#include <sqlite3.h>
#include <tests/persistence_contract/ActivitySamples.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
namespace anof::infrastructure::sqlite {
Result<void> seedTransferUpload(SqliteTransactionContext&, const Upload&);
}
namespace {
using namespace anof;
using namespace anof::testing;
using Timer = std::chrono::steady_clock;
constexpr UtcTime now{ std::chrono::seconds{ 1800000000 } };

/// 只有列出的维度和组合可以进入测量，防止参数错误产生无界夹具。
struct Scale {
    int members = 0, directories = 0, active = 0, history = 0, trash = 0, events = 0;
};

Scale scaleFor(const std::string& axis, int n) {
    Scale s;
    if (axis == "empty" && n == 0) return s;
    if (n < 1 || n > 10000) throw std::invalid_argument("invalid size");
    if (axis == "users" && n <= 32)
        s.members = n;
    else if (axis == "nodes")
        s.directories = n;
    else if (axis == "active" && n <= 32)
        s.active = n;
    else if (axis == "history")
        s.history = n;
    else if (axis == "trash" && n <= 1000)
        s.trash = n;
    else if (axis == "audit")
        s.events = n;
    else
        throw std::invalid_argument("invalid dimension or size");
    return s;
}

/// 各种子按类型和编号生成固定 UUID，不依赖随机源或机器时钟。
template <class Id>
Id key(int index) {
    return Id::parse("12345678-1234-4234-8234-" + std::to_string(100000000000LL + index)).value();
}
NodeCount count(int n) { return NodeCount::from(n).value(); }
ByteCount bytes(int n) { return ByteCount::from(n).value(); }

/// 历史模拟发布后永久删除。每条仍需核对节点已消失，避免同时增长文件树。
Upload upload(int index, bool completed) {
    auto deadline = makeUploadDeadline(now, {}).value();
    UploadTarget target{ key<NodeId>(1), "upload-" + std::to_string(index) };
    Upload u{ key<UploadId>(index), key<UserId>(1), key<OperationId>(index), { key<SpaceId>(1), target, FileLength::from(16).value(), {} }, target, {}, UploadState::Open, {}, {}, {}, StagingLocation::Temporary, {}, now, now, uploadExpiry(now, now, deadline).value(), {}, {}, false, false, {}, deadline, {} };
    if (completed) {
        u.state = UploadState::Completed;
        u.location = StagingLocation::Object;
        u.actualSha256 = Sha256::parse(std::string(64, 'a')).value();
        u.pendingBlobId = key<BlobId>(index);
        u.durableOffset = UploadOffset::from(16).value();
        u.resultNodeId = key<NodeId>(50000 + index);
        u.terminalAt = now;
        u.resultDeletedAt = now;
        u.forgetAfter = now + std::chrono::hours(24 * 30);
    }
    if (!validateUpload(u)) throw std::runtime_error("invalid upload seed");
    return u;
}

/// 一个公共空间和每账户一个私有空间。目录和回收成员只挂在管理员的私有树。
DriveSeed makeSeed(Scale s) {
    DriveSeed data{};
    auto& m = data.transfer.metadata;
    const auto admin = key<UserId>(1);
    const auto common = key<SpaceId>(0);
    const auto home = key<SpaceId>(1);
    const QuotaDelta limit{ bytes(1048576), count(100000) };
    m.spaces.push_back({ common, SpaceKind::Public, {}, key<NodeId>(0) });
    m.nodes.push_back({ { key<NodeId>(0), common, {}, "", admin, {}, now, now }, {}, false });
    m.quotas.push_back({ SpaceQuota{ common }, { limit, { {}, count(1) }, {} } });
    for (int i = 1; i <= 1 + s.members; ++i) {
        const auto user = key<UserId>(i);
        const auto space = key<SpaceId>(i);
        m.users.push_back({ { user, i == 1 ? UserRole::Administrator : UserRole::Member, {} }, true });
        m.spaces.push_back({ space, SpaceKind::Private, user, key<NodeId>(i) });
        m.nodes.push_back({ { key<NodeId>(i), space, {}, "", user, {}, now, now }, {}, false });
        const auto used = count(1 + (i == 1 ? s.directories + s.trash : 0));
        const auto active = i == 1 ? s.active : 0;
        m.quotas.push_back({ SpaceQuota{ space }, { limit, { {}, used }, { bytes(16 * active), count(active) } } });
        m.quotas.push_back({ PublicContributionQuota{ common, user }, { limit, { {}, count(i == 1 ? 1 : 0) }, {} } });
    }
    for (int i = 0; i < s.directories; ++i) {
        m.nodes.push_back({ { key<NodeId>(100 + i), home, key<NodeId>(1), "dir-" + std::to_string(i), admin, {}, now, now }, {}, false });
    }
    if (s.trash) {
        // 单棵浅树，区分反复展开同一条目和回收站分页本身的费用。
        const auto id = key<TrashId>(1);
        const auto root = key<NodeId>(20000);
        data.trashEntries.push_back({ id, home, root, key<NodeId>(1), "removed", NodeKind::Directory, admin, now, trashExpiry(now).value(), {}, count(s.trash), {}, admin });
        data.trashPaths.emplace_back(id, SpacePath::parse({ "removed" }).value());
        for (int i = 0; i < s.trash; ++i) {
            const auto node = key<NodeId>(20000 + i);
            std::optional<NodeId> parent;
            if (i) parent = root;
            m.nodes.push_back({ { node, home, parent, i ? "item-" + std::to_string(i) : "removed", admin, {}, now, now }, {}, true });
            data.memberships.emplace_back(node, id);
        }
    }
    data.nodeAccounting = { count(static_cast<int>(m.nodes.size())), count(s.active), {} };
    data.transfer.storage = { bytes(1048576), {}, bytes(16 * s.active), {} };
    for (int i = 0; i < s.active + s.history; ++i) data.transfer.uploads.push_back(upload(i + 1, i >= s.active));
    return data;
}

using Backend = infrastructure::sqlite::testing::SqliteTestDriveBackend;

/// 只填充历史表，同一微秒的事件共用主体，各有独立请求号。
void appendEvents(Backend& backend, int n) {
    if (!n) return;
    auto store = backend.connect().value();
    auto tx = store->beginWrite().value();
    for (int i = 1; i <= n; ++i) {
        if (!tx->identityAudit().append({ key<RequestId>(i), now, DisplayNameChanged{ key<UserId>(1) } }))
            throw std::runtime_error("audit seed failed");
    }
    if (!tx->commit()) throw std::runtime_error("audit seed commit failed");
}

using namespace infrastructure::sqlite;
void check(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}
template <class T>
void require(const Result<T>& r) { check(bool(r), "repository operation failed"); }
long long elapsed(Timer::time_point start) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(Timer::now() - start).count();
}
struct Metrics {
    long long sql = 0, scan = 0, vm = 0, sort = 0, sync = 0, calls = 0;
};
// 单线程独占临时连接。保留原 VFS 的同步实现和返回值。
const sqlite3_io_methods* original;
Metrics metrics;
int syncFile(sqlite3_file* file, int flags) {
    auto start = Timer::now();
    int rc = original->xSync(file, flags);
    metrics.sync += elapsed(start);
    ++metrics.calls;
    return rc;
}
class WalTimer {
public:
    explicit WalTimer(sqlite3* db) {
        check(sqlite3_file_control(db, "main", SQLITE_FCNTL_JOURNAL_POINTER, &file_) == SQLITE_OK && file_ && file_->pMethods, "missing WAL");
        original = file_->pMethods;
        methods_ = *original;
        methods_.xSync = syncFile;
        file_->pMethods = &methods_;
    }
    ~WalTimer() { file_->pMethods = original; }
    WalTimer(const WalTimer&) = delete;
    WalTimer& operator=(const WalTimer&) = delete;

private:
    sqlite3_file* file_ = nullptr;
    sqlite3_io_methods methods_{};
};
int profile(unsigned, void*, void* ptr, void*) {
    auto* stmt = static_cast<sqlite3_stmt*>(ptr);
    ++metrics.sql;
    metrics.scan += sqlite3_stmt_status(stmt, SQLITE_STMTSTATUS_FULLSCAN_STEP, 1);
    metrics.vm += sqlite3_stmt_status(stmt, SQLITE_STMTSTATUS_VM_STEP, 1);
    metrics.sort += sqlite3_stmt_status(stmt, SQLITE_STMTSTATUS_SORT, 1);
    return 0;
}
void report(const std::string& op, long long ns, long long rows = 0) {
    std::cout << op << ',' << ns << ',' << metrics.sql << ',' << metrics.scan << ',' << metrics.vm << ',' << metrics.sort << ',' << metrics.calls << ',' << metrics.sync << ',' << rows << '\n';
    metrics = {};
}
Upload staged() {
    auto u = upload(42, false);
    u.state = UploadState::Committing;
    u.pendingBlobId = key<BlobId>(42);
    u.actualSha256 = Sha256::parse(std::string(64, 'a')).value();
    u.durableOffset = UploadOffset::from(16).value();
    check(bool(validateUpload(u)), "bad staged upload");
    return u;
}
// 只计最终元数据事务。发布使用夹具预置的已封存上传，不模拟磁盘移动。
void writeBody(SqliteTransactionContext& ctx, const std::string& op, int index) {
    auto user = key<UserId>(1);
    auto request = key<RequestId>(50000 + index);
    auto space = key<SpaceId>(1);
    auto parent = key<NodeId>(1);
    auto child = key<NodeId>(30000);
    SessionDigest digest(SessionDigest::Bytes{ 1 });
    SqliteIdentityAuditRepository identity(ctx);
    SqliteSessionRepository sessions(ctx);
    SqliteQuotaRepository quotas(ctx);
    SqliteNodeRepository nodes(ctx);
    SqliteNodeAccountingRepository ledger(ctx);
    SpaceQuota scope{ space };
    if (op == "login") {
        require(sessions.insert({ digest, user, {}, CredentialMode::Bearer, now, now + std::chrono::hours(1), LoginOrigin{ AuthenticationSource::ipv4({ 192, 0, 2, 1 }), {} } }));
        require(identity.append({ request, now, SessionCreated{ user, LoginFact{ CredentialMode::Bearer, LoginOrigin{ AuthenticationSource::ipv4({ 192, 0, 2, 1 }), {} } } } }));
    } else if (op == "display") {
        require(SqliteUserRepository(ctx, { 8192, 1, 1 }).setDisplayName(user, {}, DisplayName::parse("Probe").value(), now));
        require(identity.append({ request, now, DisplayNameChanged{ user } }));
    } else if (op == "revoke") {
        check(sessions.revoke({ digest, CredentialMode::Bearer }, user, now).value(), "not revoked");
        require(identity.append({ request, now, SessionRevoked{ user, RevocationKind::Logout, SessionCount::from(1).value() } }));
    } else if (op == "mkdir") {
        require(quotas.chargeUsed(scope, { {}, count(1) }));
        require(ledger.chargeUsed(count(1)));
        require(nodes.insertDirectory({ child, space, parent, "probe", user, now }));
        require(nodes.advanceRevision(parent, {}, now));
        require(SqliteAuditRepository(ctx).append({ user, space, child, parent, request, now }));
    } else if (op == "rename" || op == "move") {
        SqliteTreeRepository tree(ctx);
        auto snapshot = tree.activeSubtree(child, {}).value();
        bool moving = op == "move";
        auto destination = moving ? key<NodeId>(100) : parent;
        require(tree.move({ snapshot, { child, Revision::from(moving ? 2 : 1).value() }, destination, "renamed", now }));
        DriveAction action = NodeRenamed{ child };
        if (moving) action = NodeMoved{ child, parent, destination };
        require(SqliteDriveAuditRepository(ctx).append({ request, now, user, action }));
    } else {
        SqliteUploadRepository uploads(ctx);
        SqliteStorageRepository storage(ctx);
        infrastructure::sqlite::detail::ContentRows contents(ctx);
        QuotaDelta delta{ bytes(16), count(1) };
        bool publish = op == "publish";
        auto u = publish ? staged() : upload(43, false);
        auto content = key<ContentId>(publish ? 42 : 43);
        if (!publish) {
            u.state = UploadState::Creating;
            require(uploads.insert(u));
            require(contents.registerContent(u.id, { content, ContentFormat::Plain, u.original.length }));
            require(storage.reserve(delta.bytes));
            require(ledger.reserve(delta.nodes));
            require(quotas.reserve(scope, delta));
        } else {
            Blob blob{ *u.pendingBlobId, u.original.length, *u.actualSha256, ContentFormat::Plain, content };
            require(SqliteBlobRepository(ctx).insert({ blob, BlobState::Available, now, now, {}, {}, {}, bytes(16), {} }));
            require(contents.publishContent(u.id, u.generation, blob.id));
            require(storage.publishReservation(bytes(16)));
            require(ledger.commitReservation(delta.nodes));
            require(quotas.commitReservation(scope, delta));
            auto file = key<NodeId>(30001);
            require(nodes.insertFile({ { file, space, parent, u.target.name, user, now }, blob.id }));
            require(nodes.advanceRevision(parent, Revision::from(4).value(), now));
            auto next = u;
            next.generation = u.generation.add(1).value();
            next.state = UploadState::Completed;
            next.location = StagingLocation::Object;
            next.resultNodeId = file;
            next.terminalAt = now;
            next.forgetAfter = now + std::chrono::hours(24 * 30);
            require(uploads.replace(u.id, { u.state, u.generation, u.durableOffset }, next));
        }
        require(SqliteTransferAuditRepository(ctx).append({ publish ? TransferEventKind::Publish : TransferEventKind::Create, request, user, u.id, now, {} }));
    }
}
void writes(SqliteConnection& db, bool all) {
    WalTimer timer(db.handle());
    bool active = false;
    int index = 0;
    for (std::string op : { "login", "display", "revoke", "mkdir", "rename", "move", "register", "publish" }) {
        SqliteTransactionContext ctx(db, active);
        auto start = Timer::now();
        require(ctx.begin());
        writeBody(ctx, op, ++index);
        auto body = elapsed(start);
        auto bodyStats = metrics;
        metrics = {};
        start = Timer::now();
        long long verify = 0;
        Metrics checks;
        require(ctx.commit([&]() -> Result<void> {
            verify = elapsed(start);
            checks = metrics;
            metrics = {};
            start = Timer::now();
            return {};
        }));
        auto commit = elapsed(start);
        auto commits = metrics;
        check(commits.calls > 0, "missing sync");
        metrics = bodyStats;
        report(op + ".write", body);
        metrics = checks;
        report(op + ".verify", verify);
        metrics = commits;
        report(op + ".commit", commit);
        if (!all) break;
    }
}
using Numbers = std::vector<long long>;
Numbers query(SqliteConnection& db, const std::string& sql, bool explain = false) {
    sqlite3_stmt* raw = nullptr;
    std::string text = explain ? "EXPLAIN QUERY PLAN " + sql : sql;
    if (sqlite3_prepare_v2(db.handle(), text.c_str(), -1, &raw, nullptr) != SQLITE_OK) throw std::runtime_error(sqlite3_errmsg(db.handle()));
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> stmt(raw, sqlite3_finalize);
    if (explain) std::cerr << sql << '\n';
    Numbers values;
    int rc;
    while ((rc = sqlite3_step(raw)) == SQLITE_ROW) {
        if (explain)
            std::cerr << "  " << sqlite3_column_text(raw, 3) << '\n';
        else
            for (int i = 0; i < sqlite3_column_count(raw); ++i) {
                check(sqlite3_column_type(raw, i) == SQLITE_INTEGER, "non-integer");
                values.push_back(sqlite3_column_int64(raw, i));
            }
    }
    check(rc == SQLITE_DONE, "query failed");
    return values;
}
// 所有来源或子查询只借用同一快照和进度处理器。超限时中止本轮，不重置预算续跑。
template <class Work>
void measure(SqliteConnection& db, const std::string& name, Work work) {
    for (int i = 0; i < 22; ++i) {
        metrics = {};
        auto start = Timer::now();
        std::size_t candidates = 0;
        {
            bool active = false;
            SqliteTransactionContext ctx(db, active);
            require(ctx.beginRead());
            QueryBudget budget;
            infrastructure::sqlite::detail::QueryGuard guard(db, budget);
            candidates = work(ctx);
            check(candidates <= budget.candidates && !guard.exceeded(), "query budget exceeded");
        }
        report(name, elapsed(start), static_cast<long long>(candidates));
    }
}
// 主集合按节点、引用对象及活动上传计数。对照组强制关闭引用索引，暴露分组排序开销。
void storage(SqliteConnection& db, Scale scale, bool shared, bool encrypted, bool indexed) {
    std::string trees =
        "SELECT count(*) FILTER(WHERE n.kind=1 AND n.trashed=0),count(*) FILTER(WHERE n.kind=0 AND n.trashed=0),coalesce(sum(b.size) FILTER(WHERE n.trashed=0),0),"
        "count(*) FILTER(WHERE n.kind=1 AND n.trashed=1),count(*) FILTER(WHERE n.kind=0 AND n.trashed=1),coalesce(sum(b.size) FILTER(WHERE n.trashed=1),0) "
        "FROM nodes n LEFT JOIN blobs b ON b.id=n.blob_id WHERE n.parent_id IS NOT NULL OR n.trash_entry_id IS NOT NULL";
    std::string objects = "WITH refs AS (SELECT blob_id,count(*) n FROM nodes ";
    objects += indexed ? "" : "NOT INDEXED ";
    objects += "WHERE blob_id IS NOT NULL GROUP BY blob_id) SELECT count(*),coalesce(sum(size),0),count(*) FILTER(WHERE n>1),coalesce(sum(n),0),coalesce(sum(file_bytes-size),0),coalesce(sum(index_bytes),0) FROM refs JOIN blobs ON blobs.id=refs.blob_id";
    std::string uploads = "SELECT count(*),coalesce(sum(durable_offset),0),coalesce(sum(length-durable_offset),0) FROM uploads WHERE state<5";
    std::string ledger = "SELECT reserved_bytes,retained_bytes FROM storage_accounting WHERE singleton=1";
    for (auto& sql : { trees, objects, uploads, ledger }) query(db, sql, true);
    std::string name = shared ? (encrypted ? "encrypted" : "plain") : "storage";
    Numbers expectedTree = shared ? Numbers{ 3, 1, 65538, 2, 2, 65538 } : Numbers{ 0, scale.directories, 0, 0, scale.trash, 0 };
    Numbers expectedObjects = shared ? Numbers{ 3, 65538, 1, 5, encrypted ? 688 : 0, encrypted ? 96 : 0 } : Numbers(6);
    Numbers expectedUploads = shared ? Numbers{ 1, 4, 6 } : Numbers{ scale.active, 0, 16 * scale.active };
    Numbers expectedLedger = shared ? Numbers{ encrypted ? 299 : 10, encrypted ? 66322 : 65538 } : Numbers{ 16 * scale.active, 0 };
    measure(db, name + (indexed ? ".index" : ".scan"), [&](SqliteTransactionContext& ctx) {
        auto t = query(db, trees);
        auto o = query(db, objects);
        auto u = query(db, uploads);
        check(t == expectedTree && o == expectedObjects && u == expectedUploads && query(db, ledger) == expectedLedger, "composition mismatch");
        auto gc = SqliteBlobRepository(ctx).gcStatistics().value();
        check(!gc.pendingBytes.value() && !gc.quarantinedBytes.value() && !gc.unavailableBytes.value(), "unexpected GC");
        return static_cast<std::size_t>(t[0] + t[1] + t[3] + t[4] + o[0] + u[0]);
    });
}
void sharedTrial(bool encrypted) {
    infrastructure::sqlite::testing::SqliteTestMetadataBackend backend;
    auto seed = sharedTreeSeed(key<UserId>(1), key<UserId>(2), now);
    require(backend.reset(seed));
    auto db = SqliteConnection::open(backend.databasePath()).value();
    bool active = false;
    {
        SqliteTransactionContext ctx(*db, active);
        require(ctx.begin());
        auto u = upload(1, false);
        u.original.spaceId = seed.spaces.front().id;
        u.original.length = FileLength::from(10).value();
        u.durableOffset = UploadOffset::from(4).value();
        require(seedTransferUpload(ctx, u));
        require(db->execute(plainUploadOwners));
        require(db->execute("UPDATE storage_accounting SET reserved_bytes=10,retained_bytes=65538"));
        require(ctx.commit());
    }
    if (encrypted) {
        // 只投影加密开销。保留主库的实际引用，不改动不可变的内容绑定。
        require(db->execute("CREATE TEMP VIEW blobs AS SELECT id,size,state,unreferenced_at,size+176+40*((size+32767)/32768) file_bytes,24*((size+32767)/32768) index_bytes,size+176+64*((size+32767)/32768) charged_bytes FROM main.blobs"));
        require(db->execute("CREATE TEMP VIEW storage_accounting AS SELECT singleton,(SELECT sum(charged_bytes) FROM temp.blobs) retained_bytes,(SELECT sum(length+176+64*((length+32767)/32768)+40+min(32767,length-1)) FROM uploads WHERE state<5) reserved_bytes FROM main.storage_accounting"));
    }
    sqlite3_trace_v2(db->handle(), SQLITE_TRACE_PROFILE, profile, nullptr);
    for (bool indexed : { false, true }) storage(*db, {}, true, encrypted, indexed);
}
// 投影表只保留检索列。来源 1～3 有个人事件，来源 4 只公开 kind=6，5、6 为本地操作。
using Event = std::pair<int, int>;  // 来源、负序号，所有事件同一微秒。
std::string table(int source) { return "probe_" + std::to_string(source); }
void page(SqliteConnection& db, const std::string& variant, const std::string& scope, int n, int offset, const std::string& label) {
    std::vector<Event> truth;
    bool personal = scope == "self" || scope == "missing";
    bool split = scope == "split";
    bool filter = scope == "member" || split;
    for (int i = 1; i <= n; ++i) {
        int source = (i - 1) % 6 + 1;
        int seq = (i - 1) / 6 + 1;
        if (source == 4 && seq % 7 != 1) continue;
        if (personal && (source > 3 || scope == "missing" || seq % 41 != 1)) continue;
        if (filter && (source > 4 || ((source == 4 || seq % 41 != 1) && seq % 53 != 1))) continue;
        truth.emplace_back(source, -seq);
    }
    std::sort(truth.begin(), truth.end());
    constexpr int limit = 10;
    if (offset < 0) offset = static_cast<int>(truth.size()) + offset;
    check(offset >= 0 && static_cast<std::size_t>(offset) <= truth.size(), "bad page");
    std::vector<std::pair<int, std::string>> statements;
    int sources = personal ? 3 : (filter ? 4 : 6);
    for (int source = 1; source <= sources; ++source) {
        std::string predicate = source == 4 ? "kind=6" : "1";
        if (personal) predicate += scope == "missing" ? " AND subject=99" : " AND subject=1";
        if (filter && !split) predicate += source == 4 ? " AND actor=1" : " AND (subject=1 OR actor=1)";
        if (offset) {
            auto [prior, neg] = truth[static_cast<std::size_t>(offset - 1)];
            if (source == prior)
                predicate += " AND (occurred_at,sequence)<(1800000000000000," + std::to_string(-neg) + ")";
            else
                predicate += source < prior ? " AND occurred_at<1800000000000000" : " AND occurred_at<=1800000000000000";
        }
        auto add = [&](const std::string& condition) {
            std::string sql = "SELECT sequence FROM " + table(source) + " WHERE " + predicate + condition + " ORDER BY occurred_at DESC,sequence DESC LIMIT 11";
            query(db, sql, true);
            statements.emplace_back(source, sql);
        };
        if (split) {
            if (source <= 3) add(" AND subject=1");
            add(" AND actor=1 AND subject IS NOT 1");
        } else
            add("");
    }
    truth.erase(truth.begin(), truth.begin() + offset);
    if (truth.size() > limit + 1) truth.resize(limit + 1);
    measure(db, variant + "." + scope + "." + label, [&](SqliteTransactionContext&) {
        std::vector<Event> results;
        for (auto& [source, sql] : statements)
            for (auto seq : query(db, sql)) results.emplace_back(source, -static_cast<int>(seq));
        auto candidates = results.size();
        std::sort(results.begin(), results.end());
        if (results.size() > limit + 1) results.resize(limit + 1);
        check(results == truth, "page mismatch");
        return candidates;
    });
}
// 同一临时库的保存点回滚每轮写入。对比维护索引的 SQL 工作量，排除 COMMIT 同步。
void audit(SqliteConnection& db, int n, bool indexed) {
    std::string variant = indexed ? "extra" : "expiry";
    auto pages = [&]() { return query(db, "PRAGMA page_count")[0] - query(db, "PRAGMA freelist_count")[0]; };
    auto before = pages();
    require(db.beginWrite());
    for (int source = 1; source <= 6; ++source) {
        auto t = table(source);
        require(db.execute("CREATE TABLE " + t + "(sequence INTEGER PRIMARY KEY AUTOINCREMENT,occurred_at INTEGER NOT NULL,subject INTEGER,actor INTEGER,kind INTEGER) STRICT"));
        require(db.execute("CREATE INDEX " + t + "_expiry ON " + t + "(occurred_at,sequence)"));
        if (indexed) {
            if (source <= 3) require(db.execute("CREATE INDEX " + t + "_subject ON " + t + "(subject,occurred_at,sequence)"));
            if (source <= 4) require(db.execute("CREATE INDEX " + t + "_actor ON " + t + "(actor,occurred_at,sequence)"));
            if (source == 4) require(db.execute("CREATE INDEX " + t + "_public ON " + t + "(occurred_at,sequence) WHERE kind=6"));
        }
        auto size = std::to_string((n + 6 - source) / 6);
        std::string subject = source <= 3 ? "CASE WHEN i%41=1 THEN 1 ELSE 2 END" : "NULL";
        std::string actor = source <= 4 ? "CASE WHEN i%53=1 THEN 1 ELSE 3 END" : "NULL";
        std::string kind = source == 4 ? "CASE WHEN i%7=1 THEN 6 ELSE 0 END" : "0";
        require(db.execute("WITH RECURSIVE nums(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM nums WHERE i<" + size + ") INSERT INTO " + t + " SELECT i,1800000000000000," + subject + "," + actor + "," + kind + " FROM nums WHERE i<=" + size));
    }
    require(db.commit());
    std::cerr << variant << " pages " << pages() - before << '\n';
    for (auto scope : { "self", "missing", "member", "admin" }) page(db, variant, scope, n, 0, "first");
    if (indexed) page(db, variant, "split", n, 0, "first");
    if (n) {
        page(db, variant, "admin", n, n / 20 * 10, "middle");
        page(db, variant, "admin", n, -5, "last");
        if (n >= 1000) page(db, variant, "self", n, -5, "last");
    }
    std::string insert = "WITH RECURSIVE nums(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM nums WHERE i<200) INSERT INTO probe_1 SELECT NULL,1800000000000000,2,3,0 FROM nums";
    std::string erase = "DELETE FROM probe_1 WHERE sequence IN (SELECT sequence FROM probe_1 WHERE occurred_at<=1800000000000000 ORDER BY occurred_at,sequence LIMIT 200)";
    query(db, erase, true);
    require(db.beginWrite());
    for (int i = 0; i < 22; ++i) {
        require(db.execute("SAVEPOINT sample"));
        for (auto& sql : { insert, erase }) {
            metrics = {};
            auto start = Timer::now();
            require(db.execute(sql));
            auto ns = elapsed(start);
            check(sqlite3_changes(db.handle()) == 200, "audit batch mismatch");
            report(variant + (sql == insert ? ".insert" : ".delete"), ns, 200);
        }
        require(db.execute("ROLLBACK TO sample;RELEASE sample"));
    }
    for (int j = 1; j <= 6; ++j) require(db.execute("DROP TABLE " + table(j)));
    require(db.commit());
}
// 单独采集提交检查的执行计划，避免 EXPLAIN 污染计时。
void plans(SqliteConnection& db) {
    std::vector<std::string> sql;
    auto capture = [](unsigned, void* out, void* stmt, void*) {
        static_cast<std::vector<std::string>*>(out)->emplace_back(sqlite3_sql(static_cast<sqlite3_stmt*>(stmt)));
        return 0;
    };
    sqlite3_trace_v2(db.handle(), SQLITE_TRACE_STMT, capture, &sql);
    auto result = verifyDriveMembership(db);
    sqlite3_trace_v2(db.handle(), 0, nullptr, nullptr);
    require(result);
    std::cerr << "page_count " << query(db, "PRAGMA page_count")[0] << " page_size " << query(db, "PRAGMA page_size")[0] << '\n';
    for (const auto& statement : sql) query(db, statement, true);
}
// 只测实际变化的索引项。每轮回到同一保存点，单列 SQL 写入成本。
void timedWrite(SqliteConnection& db, const std::string& name, const std::string& sql, int countRows) {
    metrics = {};
    auto start = Timer::now();
    require(db.execute(sql));
    auto ns = elapsed(start);
    check(sqlite3_changes(db.handle()) == countRows, "unexpected row count");
    report(name, ns, countRows);
}
void trashChanges(SqliteConnection& db, int n, const std::string& variant) {
    const auto root = "'" + key<NodeId>(20000).toString() + "'";
    auto restore = "UPDATE nodes SET parent_id=CASE WHEN id=" + root + " THEN '" + key<NodeId>(1).toString() + "' ELSE parent_id END,trashed=0,trash_entry_id=NULL WHERE trash_entry_id='" + key<TrashId>(1).toString() + "'";
    auto detach = "UPDATE nodes SET parent_id=CASE WHEN id=" + root + " THEN NULL ELSE parent_id END,trashed=1,trash_entry_id='" + key<TrashId>(1).toString() + "' WHERE name<>''";
    auto purge = "DELETE FROM nodes WHERE trash_entry_id='" + key<TrashId>(1).toString() + "'";
    for (int i = 0; i < 22; ++i) {
        require(db.beginWrite());
        timedWrite(db, variant + ".restore", restore, n);
        timedWrite(db, variant + ".detach", detach, n);
        timedWrite(db, variant + ".purge", purge, n);
        require(db.rollback());
    }
}
struct Trace {
    long long candidates = 0;
    std::vector<std::string> plans;
};
int activityTrace(unsigned kind, void* data, void* ptr, void* extra) {
    auto& trace = *static_cast<Trace*>(data);
    auto* stmt = static_cast<sqlite3_stmt*>(ptr);
    if (kind == SQLITE_TRACE_ROW) ++trace.candidates;
    if (kind == SQLITE_TRACE_PROFILE) return profile(kind, nullptr, ptr, extra);
    if (kind == SQLITE_TRACE_STMT) {
        auto* text = sqlite3_expanded_sql(stmt);
        if (text) trace.plans.emplace_back(text);
        sqlite3_free(text);
    }
    return 0;
}
/// 通过正式快照读最大页，逐轮核对顺序及结果数量，计数仅涵盖活动流。
void actualQuery(SqliteConnection& db, const std::string& variant, const std::string& name, ActivityQuery q) {
    bool active = false;
    int expected = -1;
    for (int i = 0; i < 22; ++i) {
        auto read = makeSqliteReadSnapshot(db, active, { 8192, 1, 1 }).value();
        auto& reader = dynamic_cast<ActivityReader&>(*read);
        Trace trace;
        sqlite3_trace_v2(db.handle(), SQLITE_TRACE_ROW | SQLITE_TRACE_PROFILE | (i == 0 ? SQLITE_TRACE_STMT : 0), activityTrace, &trace);
        metrics = {};
        auto start = Timer::now();
        auto observe = [&](const auto& result) {
            auto ns = elapsed(start);
            sqlite3_trace_v2(db.handle(), 0, nullptr, nullptr);
            require(result);
            auto& rows = result.value().items;
            if (expected < 0) expected = static_cast<int>(rows.size());
            check(static_cast<int>(rows.size()) == expected && expected <= 200, "page size changed");
            for (std::size_t j = 1; j < rows.size(); ++j) check(rows[j - 1].position.precedes(rows[j].position), "order");
            report(variant + "." + name, ns, trace.candidates);
        };
        if (q.binding.scope == ActivityScope::Admin)
            observe(reader.auditEvents(q));
        else
            observe(reader.securityEvents(q));
        if (!i) {
            std::cerr << variant << " " << name << " result " << expected << '\n';
            for (auto& sql : trace.plans) query(db, sql, true);
        }
    }
}
void formalTrial(int n) {
    check(n == 100 || n == 1000 || n == 10000, "bad scale");
    const auto actor = "'" + key<UserId>(1).toString() + "'", member = "'" + key<UserId>(2).toString() + "'", request = "'" + key<RequestId>(1).toString() + "'";
    auto series = [](int countRows) { return "WITH RECURSIVE rows(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM rows WHERE i<" + std::to_string(countRows) + ") "; };
    auto subject = "CASE WHEN i%41=1 THEN " + member + " ELSE " + actor + " END";
    auto identity = "INSERT INTO identity_audit_events(subject_user_id,request_id,action,occurred_at,mode,source_ip,client_name,platform) SELECT " + subject + "," + request + ",'login_failed',1800000000000000,1,zeroblob(16),'Desktop',4 FROM rows";
    auto policy = "INSERT INTO transfer_policy_audit_events(request_id,occurred_at,actor_id,kind,user_id,new_up,old_revision,new_revision) SELECT " + request + ",1800000000000000," + actor + ",0," + subject + ",3,1,2 FROM rows";
    auto budget = "INSERT INTO transfer_audit_events(kind,request_id,actor_id,occurred_at,upload_id,old_budget,new_budget) SELECT CASE WHEN i%7=1 THEN 6 ELSE 0 END," + request + "," + actor + ",1800000000000000,CASE WHEN i%7<>1 THEN " + request + " END,CASE WHEN i%7=1 THEN 10 END,CASE WHEN i%7=1 THEN 20 END FROM rows";
    for (bool indexed : { false, true }) {
        Backend backend;
        require(backend.reset(makeSeed(scaleFor("users", 1))));
        auto db = SqliteConnection::open(backend.databasePath()).value();
        if (!indexed) require(db->execute("DROP INDEX identity_subject;DROP INDEX policy_subject;DROP INDEX deletion_subject;DROP INDEX budget_activity"));
        auto variant = std::string(indexed ? "index" : "base");
        require(db->beginWrite());
        auto prefix = series(n / 5);
        for (auto& sql : { identity, policy, budget }) require(db->execute(prefix + sql));
        require(db->execute(prefix + "INSERT INTO user_limit_audit_events(operation_id,actor,old_limit,new_limit,occurred_at) SELECT " + request + ",'local_operator',1,2,1800000000000000 FROM rows"));
        require(db->execute(series(n / 5 - 2) + "INSERT INTO maintenance_audit_events(actor,run_id,operation_id,kind,outcome,occurred_at) SELECT 'local_operator'," + request + "," + request + ",0,1,1800000000000000 FROM rows"));
        require(db->execute("INSERT INTO deletion_audit_events(user_id,actor_id,request_id,kind,occurred_at) VALUES(" + member + "," + actor + "," + request + ",0,1800000000000000),(" + member + "," + actor + "," + request + ",1,1800000000000000)"));
        require(db->commit());
        std::cerr << variant << " pages " << query(*db, "PRAGMA page_count")[0] - query(*db, "PRAGMA freelist_count")[0] << '\n';
        ActivityQuery q{ { key<InstanceId>(1), key<UserId>(2), ActivityScope::Self, {}, {}, {}, {}, {}, {}, PageSize::from(200).value() }, {}, now, {} };
        actualQuery(*db, variant, "self", q);
        q.binding.viewer = key<UserId>(3);
        actualQuery(*db, variant, "empty", q);
        q.binding.viewer = key<UserId>(1);
        q.binding.scope = ActivityScope::Admin;
        actualQuery(*db, variant, "admin", q);
        q.binding.related = key<UserId>(2);
        actualQuery(*db, variant, "member", q);
        q.binding.related.reset();
        q.after = ActivityPosition{ now, ActivitySource::Policy, ActivitySequence::from(n / 10).value() };
        actualQuery(*db, variant, "middle", q);
        sqlite3_trace_v2(db->handle(), SQLITE_TRACE_PROFILE, profile, nullptr);
        require(db->beginWrite());
        for (int i = 0; i < 22; ++i) {
            require(db->execute("SAVEPOINT probe"));
            timedWrite(*db, variant + ".insert", series(200) + identity, 200);
            timedWrite(*db, variant + ".delete", "DELETE FROM identity_audit_events WHERE sequence IN (SELECT sequence FROM identity_audit_events WHERE occurred_at<1800000000000001 ORDER BY occurred_at,sequence LIMIT 200)", 200);
            require(db->execute("ROLLBACK TO probe; RELEASE probe"));
        }
        require(db->rollback());
    }
}

// 对同一回收树的递归访问试验部分索引。建索引和 EXPLAIN 均在计时区间外进行。
void reachTrial(int n) {
    Backend backend;
    require(backend.reset(makeSeed(scaleFor("trash", n))));
    auto db = SqliteConnection::open(backend.databasePath()).value();
    for (bool indexed : { false, true }) {
        if (!indexed)
            require(db->execute("BEGIN; DROP INDEX nodes_trash_edges; COMMIT"));
        else
            require(db->execute("CREATE INDEX nodes_trash_edges ON nodes(trash_entry_id,parent_id,id) WHERE trash_entry_id IS NOT NULL"));
        plans(*db);
        std::cerr << "used_pages " << query(*db, "PRAGMA page_count")[0] - query(*db, "PRAGMA freelist_count")[0] << '\n';
        sqlite3_trace_v2(db->handle(), SQLITE_TRACE_PROFILE, profile, nullptr);
        trashChanges(*db, n, indexed ? "edges" : "base");
        for (int i = 0; i < 22; ++i) {
            require(db->beginWrite());
            metrics = {};
            auto start = Timer::now();
            require(verifyDriveMembership(*db));
            report(indexed ? "edges.verify" : "base.verify", elapsed(start));
            require(db->rollback());
        }
    }
}
void run(const std::string& axis, int n) {
    auto s = scaleFor(axis, n);
    bool all = axis == "nodes" || axis == "empty";
    auto start = Timer::now();
    Backend backend;
    auto seed = makeSeed(s);
    require(backend.reset(seed));
    appendEvents(backend, s.events);
    auto path = backend.databasePath();
    check(!std::filesystem::exists(path.string() + "-wal"), "seed WAL");
    std::cerr << "seed_ns " << elapsed(start) << " bytes " << std::filesystem::file_size(path) << '\n';
    for (int i = 0; i < 5; ++i) {
        start = Timer::now();
        auto db = openSqliteDatabase(path, { 0 }).value();
        report("open", elapsed(start));
    }
    {
        auto db = SqliteConnection::open(path).value();
        plans(*db);
        sqlite3_trace_v2(db->handle(), SQLITE_TRACE_PROFILE, profile, nullptr);
        for (bool indexed : { false, true }) storage(*db, s, false, false, indexed);
        if (all && !n) {
            sharedTrial(false);
            sharedTrial(true);
        }
        if (axis == "audit" || axis == "empty") {
            Backend experiment;
            require(experiment.reset(makeSeed({})));
            auto trial = SqliteConnection::open(experiment.databasePath()).value();
            sqlite3_trace_v2(trial->handle(), SQLITE_TRACE_PROFILE, profile, nullptr);
            for (bool indexed : { false, true }) audit(*trial, n, indexed);
        }
    }
    if (all) {
        ++s.directories;
        ++s.active;
        seed = makeSeed(s);
        seed.transfer.uploads.front() = staged();
        require(backend.reset(seed));
    }
    for (int i = 0; i < 22; ++i) {
        auto copy = path.parent_path() / "copy";
        check(!std::filesystem::exists(path.string() + "-wal"), "seed WAL");
        start = Timer::now();
        std::filesystem::copy_file(path, copy);
        metrics = {};
        report("copy", elapsed(start));
        start = Timer::now();
        auto db = SqliteConnection::open(copy).value();
        report("connect", elapsed(start));
        sqlite3_trace_v2(db->handle(), SQLITE_TRACE_PROFILE, profile, nullptr);
        metrics = {};
        writes(*db, all);
        start = Timer::now();
        db.reset();
        std::filesystem::remove(copy);
        report("close", elapsed(start));
    }
}
}  // namespace
int main(int argc, char** argv) try {
    check(argc == 3, "expected axis size");
    std::cerr << "sqlite " << sqlite3_libversion() << '\n';
    if (std::string(argv[1]) == "formal")
        formalTrial(std::stoi(argv[2]));
    else if (std::string(argv[1]) == "reach")
        reachTrial(std::stoi(argv[2]));
    else
        run(argv[1], std::stoi(argv[2]));

} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
