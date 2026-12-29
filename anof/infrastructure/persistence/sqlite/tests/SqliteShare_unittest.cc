// 通过隔离实例的真实密钥、独立连接及受控时钟验证分享授权与维护。
#include <anof/infrastructure/crypto/SodiumPasswordHasher.h>
#include <anof/infrastructure/persistence/sqlite/SqliteIdentitySql.h>
#include <anof/infrastructure/persistence/sqlite/SqliteInstanceBootstrap.h>
#include <anof/infrastructure/persistence/sqlite/SqliteInstanceMaintenance.h>
#include <anof/infrastructure/persistence/sqlite/SqliteMetadataInspection.h>
#include <anof/infrastructure/persistence/sqlite/SqliteMetadataSnapshot.h>
#include <anof/infrastructure/persistence/sqlite/SqliteSchema.h>
#include <anof/infrastructure/storage/local/LocalMaintenanceFileStore.h>
#include <anof/infrastructure/system/LinuxInstanceInitializer.h>
#include <anof/infrastructure/system/LinuxOfflineInstanceAccess.h>
#include <anof/infrastructure/system/internal/MaintenanceFiles.h>
#include <sqlite3.h>
#include <tests/persistence_contract/TestShareBackend.h>
#include <tests/support/SharingFixture.h>

#include <future>

#include "DeletionFixture.h"
#include "PlainProtection.h"

namespace anof::testing {
using namespace infrastructure;
using namespace infrastructure::sqlite;
using namespace infrastructure::sqlite::testing;
namespace sqlite = anof::infrastructure::sqlite;
namespace {
/// 每次 reset 都创建独立目录，连接借用同一实例的数据库和密钥绑定。
struct Backend final : TestShareBackend {
    std::unique_ptr<DeletionFixture> fixture;
    std::unique_ptr<ShareProtection> key;
    ContentConfiguration configuration;
    ContentBinding binding;
    Result<NodeId> reset(UserId user, NodeId directory, UtcTime now) override {
        fixture = std::make_unique<DeletionFixture>(user, configuration, binding);
        auto dir = system::detail::openInstanceRoot(fixture->database().parent_path());
        if (!dir) return dir.error();
        auto loaded = system::detail::loadShareKey(dir.value().rootFd.get(), bootstrapSeed().identity.instanceId);
        if (!loaded) return loaded.error();
        key = std::move(loaded).value();
        auto db = openSqliteDatabase(fixture->database());
        if (!db) return db.error();
        bool active = false;
        SqliteTransactionContext tx(*db.value(), active);
        if (!tx.begin()) return ErrorCode::InternalError;
        auto root = bootstrapId<NodeId>(10);
        auto space = fixture->accounts.privateSpace.toString();
        auto time = now.time_since_epoch().count();
        auto inserted = sqlite::detail::write(tx, "INSERT INTO nodes(id,space_id,parent_id,name,kind,created_by,revision,trashed,created_at,updated_at) VALUES(?1,?2,?3,'photos',0,?4,1,0,?5,?5)", { directory.toString(), space, root.toString(), user.toString(), time });
        if (!inserted) return inserted.error();
        if (!sqlite::detail::write(tx, "UPDATE space_quotas SET used_nodes=2 WHERE space_id=?1", { space }) || !sqlite::detail::write(tx, "UPDATE node_accounting SET used_nodes=used_nodes+1")) return ErrorCode::IntegrityError;
        auto done = tx.commit();
        if (!done) return done.error();
        return root;
    }
    Result<std::unique_ptr<MetadataStore>> connect() override { return openSqliteMetadataStore(fixture->database(), { bootstrapBudget, { 5000 } }); }
    const ShareProtection& protection() const override { return *key; }
    Result<void> setOwnerEnabled(bool enabled) override {
        auto db = openSqliteDatabase(fixture->database());
        if (!db) return db.error();
        return db.value()->execute(std::string("UPDATE users SET enabled=") + (enabled ? "1" : "0") + ",revision=revision+1,auth_epoch=auth_epoch+1 WHERE role=0");
    }
};
}  // namespace
std::unique_ptr<TestShareBackend> makeTestShareBackend() { return std::make_unique<Backend>(); }
}  // namespace anof::testing

namespace anof::testing {
namespace {
template <class T>
T take(Result<T> v) {
    BOOST_REQUIRE(v);
    return std::move(v).value();
}
template <class T>
void rejected(Result<T> v, ErrorCode code) {
    BOOST_REQUIRE(!v);
    BOOST_CHECK(v.error().code == code);
}
std::int64_t count(SqliteConnection& db, std::string_view sql) {
    auto s = take(SqliteStatement::prepare(db, sql));
    BOOST_REQUIRE(take(s->step()));
    return take(s->integer(0));
}
struct Link {
    ShareInfo info;
    ShareCredentials credentials;
    ShareToken token;
    Link(ShareInfo row, IssuedShare issued) : info(row), credentials{ issued.digest, std::move(issued.sealed), {} }, token(std::move(issued.token)) { info.id = issued.id; }
};
/// 外围连接和真实分享密钥在所有快照销毁后才释放。
struct Case {
    SharingClock clock;
    ShareInfo sample = clock.sample();
    Backend backend;
    NodeId root = take(backend.reset(sample.owner, sample.node, clock.now()));
    RequestId request = sharingId<RequestId>('5');
    std::unique_ptr<MetadataStore> store = take(backend.connect());
    auto write() { return take(store->beginWrite()); }
    auto db() { return take(openSqliteDatabase(backend.fixture->database())); }
    Link link(char key) {
        auto info = sample;
        info.clientShareId = sharingId<OperationId>(key);
        return Link(info, take(backend.key->issue()));
    }
    void add(const Link& l) {
        auto tx = write();
        BOOST_REQUIRE(dynamic_cast<ShareRepository&>(*tx).createShare(l.info, l.credentials, {}, request));
        BOOST_REQUIRE(tx->commit());
    }
};
}  // namespace
BOOST_FIXTURE_TEST_CASE(share_protection_and_audit, Case) {
    auto l = link('1'), other = link('2');
    auto& key = *backend.key;
    auto d = l.credentials.digest;
    BOOST_REQUIRE(take(key.matches(l.token, d)));
    BOOST_CHECK(!take(key.matches(other.token, d)));
    BOOST_CHECK(take(key.reveal(l.info.id, l.credentials.sealed, d)).view() == l.token.view());
    BOOST_CHECK(!key.reveal(other.info.id, l.credentials.sealed, d));
    d.bytes[0] ^= 1;
    BOOST_CHECK(!key.reveal(l.info.id, l.credentials.sealed, d));
    auto damaged = l.credentials.sealed;
    damaged.bytes.back() ^= 1;
    BOOST_CHECK(!key.reveal(l.info.id, damaged, l.credentials.digest));
    auto visit = take(key.issueVisit());
    BOOST_CHECK(take(key.visitDigest(visit.token)).bytes == visit.digest.bytes);
    BOOST_CHECK(visit.digest.bytes != take(key.visitDigest(take(VisitToken::parse(l.token.view())))).bytes);
    auto raw = db();
    BOOST_REQUIRE(raw->execute("CREATE TRIGGER reject_share BEFORE INSERT ON share_audit_events BEGIN SELECT raise(ABORT,'audit'); END"));
    auto tx = write();
    BOOST_CHECK(!dynamic_cast<ShareRepository&>(*tx).createShare(l.info, l.credentials, {}, request));
    BOOST_CHECK(!tx->commit());
    BOOST_CHECK_EQUAL(count(*raw, "SELECT count(*) FROM shares"), 0);
    BOOST_CHECK_EQUAL(count(*raw, "SELECT count(*) FROM share_credentials"), 0);
    BOOST_REQUIRE(raw->execute("DROP TRIGGER reject_share"));
    add(l);
    tx = write();
    auto& repo = dynamic_cast<ShareRepository&>(*tx);
    BOOST_REQUIRE(repo.recordReveal(sample.owner, l.info.id, request, clock.now()));
    BOOST_REQUIRE(repo.observe(l.info.id, ShareObservation::Visit));
    BOOST_REQUIRE(repo.observe(l.info.id, ShareObservation::Download));
    BOOST_REQUIRE(take(repo.revokeShare(sample.owner, l.info.id, request, clock.now())));
    BOOST_CHECK(!take(repo.revokeShare(sample.owner, l.info.id, request, clock.now())));
    BOOST_REQUIRE(tx->commit());
    BOOST_CHECK_EQUAL(count(*raw, "SELECT count(*) FROM shares WHERE visits=1 AND downloads=1"), 1);
    for (bool own : { false, true }) {
        tx = write();
        auto& item = dynamic_cast<ShareRepository&>(*tx);
        auto removed = item.deleteShare(own ? sample.owner : bootstrapId<UserId>(2), l.info.id, request, clock.now());
        if (!own) {
            rejected(removed, ErrorCode::NotFound);
            BOOST_CHECK(!tx->commit());
            continue;
        }
        BOOST_REQUIRE(removed);
        BOOST_REQUIRE(item.observe(l.info.id, ShareObservation::Visit));
        BOOST_REQUIRE(tx->commit());
    }
    BOOST_CHECK_EQUAL(count(*raw, "SELECT count(DISTINCT action) FROM share_audit_events"), 4);
    BOOST_CHECK_EQUAL(count(*raw, "SELECT count(*) FROM share_audit_events"), 4);
    BOOST_CHECK_EQUAL(count(*raw, "SELECT count(*) FROM shares"), 0);
    BOOST_CHECK_EQUAL(count(*raw, "SELECT count(*) FROM share_credentials"), 0);
}
BOOST_FIXTURE_TEST_CASE(share_pages_expiry_and_history_budget, Case) {
    auto a = link('1'), b = link('2');
    add(a);
    add(b);
    auto tx = write();
    auto& repo = dynamic_cast<ShareRepository&>(*tx);
    auto one = take(PageSize::from(1));
    auto left = take(repo.listShares(sample.owner, one, {}));
    BOOST_REQUIRE(left.items.size() == 1 && left.next);
    auto right = take(repo.listShares(sample.owner, one, left.next));
    BOOST_REQUIRE(right.items.size() == 1 && !right.next);
    BOOST_CHECK(left.items.front().id.toString() < right.items.front().id.toString());
    BOOST_CHECK(take(repo.findShareByKey(sample.owner, a.info.clientShareId))->id == a.info.id);
    BOOST_CHECK(!take(repo.findShareByKey(bootstrapId<UserId>(2), a.info.clientShareId)));
    BOOST_CHECK_EQUAL(take(repo.shareCounts(sample.owner, sample.expiresAt - std::chrono::microseconds(1))).total.value(), 2);
    BOOST_CHECK_EQUAL(take(repo.shareCounts(sample.owner, sample.expiresAt)).total.value(), 0);
    rejected(repo.resolve(a.info.id, sample.node, sample.expiresAt), ErrorCode::NotFound);
    BOOST_CHECK(!take(repo.revokeShare(sample.owner, a.info.id, request, sample.expiresAt)));
    BOOST_CHECK_EQUAL(take(repo.maintainShares(sample.expiresAt, {}, one)), 1U);
    BOOST_CHECK_EQUAL(take(repo.shareCounts(sample.owner, clock.now())).total.value(), 0);
    BOOST_CHECK_EQUAL(take(repo.maintainShares(sample.expiresAt + std::chrono::hours(24), {}, one)), 1U);
    BOOST_REQUIRE(tx->commit());
    auto raw = db();
    BOOST_CHECK_EQUAL(count(*raw, "SELECT count(*) FROM shares WHERE reason=2 AND invalid_at=expires_at"), 1);
    BOOST_CHECK_EQUAL(count(*raw, "SELECT count(*) FROM share_credentials"), 1);
    BOOST_CHECK_EQUAL(count(*raw, "SELECT count(*) FROM share_audit_events"), 2);
}
BOOST_FIXTURE_TEST_CASE(share_capacity_races_and_key_priority, Case) {
    for (bool global : { false, true }) {
        SharingSettings settings;
        auto a = link('1'), b = link('2');
        if (global) {
            settings.maxActiveSharesTotal = {};
            auto seed = bootstrapSeed();
            b.info.owner = seed.adminUserId;
            b.info.node = sharingId<NodeId>('c');
            auto raw = db();
            BOOST_REQUIRE(raw->execute("BEGIN;INSERT INTO nodes(id,space_id,parent_id,name,kind,created_by,revision,trashed,created_at,updated_at) VALUES('" + b.info.node.toString() + "','" + seed.privateSpaceId.toString() + "','" + seed.privateRootId.toString() + "','photos',0,'" + b.info.owner.toString() + "',1,0,200,200);UPDATE node_accounting SET used_nodes=used_nodes+1;UPDATE space_quotas SET used_nodes=used_nodes+1 WHERE space_id='" + seed.privateSpaceId.toString() + "';COMMIT"));
        } else
            settings.maxActiveSharesPerUser = {};
        auto path = backend.fixture->database();
        std::promise<void> start;
        auto go = start.get_future().share();
        auto race = [&](const Link& l) -> Result<void> {
            auto connection = openSqliteMetadataStore(path, { bootstrapBudget, { 5000 } });
            if (!connection) return connection.error();
            go.wait();
            auto tx = connection.value()->beginWrite();
            if (!tx) return tx.error();
            auto& repo = dynamic_cast<ShareRepository&>(*tx.value());
            auto created = repo.createShare(l.info, l.credentials, settings, request);
            if (!created) return created;
            return tx.value()->commit();
        };
        auto x = std::async(std::launch::async, race, std::cref(a)), y = std::async(std::launch::async, race, std::cref(b));
        start.set_value();
        auto first = x.get(), second = y.get();
        BOOST_REQUIRE(bool(first) != bool(second));
        rejected(first ? second : first, ErrorCode::ShareLimitReached);
        auto& winner = first ? a : b;
        auto tx = write();
        rejected(dynamic_cast<ShareRepository&>(*tx).createShare(winner.info, winner.credentials, settings, request), ErrorCode::ShareKeyConflict);
        BOOST_CHECK(!tx->commit());
        tx = write();
        BOOST_REQUIRE(dynamic_cast<ShareRepository&>(*tx).deleteShare(winner.info.owner, winner.info.id, request, clock.now()));
        BOOST_REQUIRE(tx->commit());
    }
}
BOOST_FIXTURE_TEST_CASE(share_tree_scope_copy_recycle_and_purge, Case) {
    auto parent = link('1');
    add(parent);
    auto raw = db();
    auto child = sharingId<NodeId>('7'), sibling = sharingId<NodeId>('8');
    auto space = backend.fixture->accounts.privateSpace;
    for (auto pair : { std::pair{ child, "a" }, std::pair{ sibling, "b" } }) {
        BOOST_REQUIRE(raw->execute("INSERT INTO nodes(id,space_id,parent_id,name,kind,created_by,revision,trashed,created_at,updated_at) VALUES('" + pair.first.toString() + "','" + space.toString() + "','" + sample.node.toString() + "','" + pair.second + "',0,'" + sample.owner.toString() + "',1,0,200,200)"));
    }
    BOOST_REQUIRE(raw->execute("UPDATE node_accounting SET used_nodes=used_nodes+2;UPDATE space_quotas SET used_nodes=used_nodes+2 WHERE space_id='" + space.toString() + "'"));
    auto nested = link('2');
    nested.info.node = child;
    nested.info.name = "a";
    add(nested);
    auto tx = write();
    auto& repo = dynamic_cast<ShareRepository&>(*tx);
    auto one = take(PageSize::from(1));
    auto page = take(repo.children(parent.info.id, sample.node, clock.now(), one, {}));
    BOOST_REQUIRE(page.next && page.items.size() == 1 && page.items.front().id == child);
    page = take(repo.children(parent.info.id, sample.node, clock.now(), one, page.next));
    BOOST_REQUIRE(!page.next && page.items.size() == 1 && page.items.front().id == sibling);
    rejected(repo.resolve(nested.info.id, sibling, clock.now()), ErrorCode::NotFound);
    auto& drive = dynamic_cast<DriveTransaction&>(*tx);
    auto tree = take(drive.tree().activeSubtree(sample.node, {}));
    auto copy = sharingId<NodeId>('9');
    DirectoryCopyPlan plan{ tree, { sample.node, {} }, space, { root, {} }, "copy", sample.owner, clock.now(), { { sample.node, copy }, { child, sharingId<NodeId>('a') }, { sibling, sharingId<NodeId>('b') } } };
    QuotaDelta delta{ {}, take(NodeCount::from(3)) };
    BOOST_REQUIRE(drive.quotas().chargeUsed(SpaceQuota{ space }, delta));
    BOOST_REQUIRE(drive.nodeAccounting().chargeUsed(delta.nodes));
    BOOST_REQUIRE(dynamic_cast<DirectoryCopyRepository&>(*tx).copyDirectory(plan, request));
    rejected(repo.resolve(parent.info.id, copy, clock.now()), ErrorCode::NotFound);
    BOOST_REQUIRE(tx->commit());
    BOOST_CHECK_EQUAL(count(*raw, "SELECT count(*) FROM shares"), 2);
    auto move = [&](NodeId to, int revision) {
        auto mutation = write();
        auto& nodes = dynamic_cast<DriveTransaction&>(*mutation).tree();
        auto before = take(nodes.activeSubtree(child, {}));
        BOOST_REQUIRE(nodes.move({ before, { child, take(Revision::from(revision)) }, to, "moved", clock.now() }));
        BOOST_REQUIRE(mutation->commit());
    };
    move(copy, 1);

    tx = write();
    rejected(dynamic_cast<ShareRepository&>(*tx).resolve(parent.info.id, child, clock.now()), ErrorCode::NotFound);
    tx.reset();
    move(sample.node, 2);
    for (bool purge : { false, true }) {
        auto trash = sharingId<TrashId>(purge ? 'e' : 'd');
        tx = write();
        auto& t = dynamic_cast<AccountDeletionTransaction&>(*tx);
        auto current = take(t.tree().activeSubtree(sample.node, {}));
        auto rev = take(Revision::from(purge ? 5 : 3));
        TrashEntry entry{ trash, space, sample.node, root, "photos", NodeKind::Directory, sample.owner, clock.now(), take(trashExpiry(clock.now())), {}, delta.nodes, delta.bytes, sample.owner };
        BOOST_REQUIRE(t.trash().insert(entry));
        BOOST_REQUIRE(t.trashPaths().insert(trash, take(SpacePath::parse({ "photos" }))));
        BOOST_REQUIRE(t.tree().detach(current, { sample.node, rev }, entry));
        BOOST_REQUIRE(tx->commit());
        tx = write();
        auto& z = dynamic_cast<AccountDeletionTransaction&>(*tx);
        auto members = take(z.tree().trashSubtree(trash, {}));
        if (purge) {
            BOOST_REQUIRE(z.tree().eraseMembers({ trash, {} }, members));
            BOOST_REQUIRE(z.quotas().releaseUsed(SpaceQuota{ space }, delta));
            BOOST_REQUIRE(z.nodeAccounting().releaseUsed(delta.nodes));
        } else {
            BOOST_REQUIRE(z.tree().restore({ members, { sample.node, take(Revision::from(4)) }, root, "photos", clock.now() }, { trash, {} }));
        }
        BOOST_REQUIRE(z.trash().erase({ trash, {} }));
        BOOST_REQUIRE(tx->commit());
        BOOST_CHECK_EQUAL(count(*db(), "SELECT count(*) FROM shares WHERE reason=1"), 2);
    }
}
BOOST_FIXTURE_TEST_CASE(share_accept_deletion_revokes_in_transaction, Case) {
    auto l = link('1');
    add(l);
    for (bool commit : { false, true }) {
        auto tx = write();
        auto& t = dynamic_cast<AccountDeletionTransaction&>(*tx);
        BOOST_REQUIRE(t.deletions().accept({ sample.owner, {}, bootstrapId<UserId>(2), request, clock.now() }));
        BOOST_CHECK_EQUAL(take(dynamic_cast<ShareRepository&>(*tx).shareCounts(sample.owner, clock.now())).total.value(), 0);
        if (commit) BOOST_REQUIRE(tx->commit());
        tx.reset();
        BOOST_CHECK_EQUAL(count(*db(), "SELECT count(*) FROM shares WHERE reason=1"), commit ? 1 : 0);
    }
}
}  // namespace anof::testing

namespace anof::testing {
// 使用真实文件引导，模拟数据库提交后到发布前的中断。续作权限不允许替换丢失的密钥。
BOOST_AUTO_TEST_CASE(share_bootstrap_pending_and_wrong_key) {
    DeletionFixture temp;
    auto root = temp.root / "target";
    std::filesystem::create_directory(root);
    std::filesystem::permissions(root, std::filesystem::perms::owner_all);
    auto initializer = system::makeLinuxInstanceInitializer();
    BOOST_REQUIRE(initializer);
    auto seed = bootstrapSeed();
    auto fresh = initializer.value()->create(root, seed.identity);
    BOOST_REQUIRE(fresh);
    InstanceConfiguration config;
    config.developmentHttp = true;
    config.sharing.maxActiveSharesTotal = take(InstanceShareLimit::from(17));
    BOOST_REQUIRE(fresh.value()->writeConfiguration(config));
    auto bootstrap = makeSqliteInstanceBootstrap({ bootstrapBudget, {} });
    BOOST_REQUIRE(bootstrap);
    BOOST_REQUIRE(bootstrap.value()->createCurrent(fresh.value()->lease(), TransferBootstrapSeed{ copyBootstrapSeed(seed), take(ByteCount::from(1024)) }));
    fresh.value().reset();
    auto pending = initializer.value()->openPending(root);
    BOOST_REQUIRE(pending);
    auto& lease = *pending.value();
    auto keys = take(system::makeLinuxShareKeyStore());
    BOOST_CHECK(!keys->create(lease));
    auto verify = [&]() { return bootstrap.value()->verifyComplete(lease.lease(), seed.identity); };
    BOOST_REQUIRE(verify());
    auto path = root / ".anof/share.key";
    auto saved = root / ".anof/saved";
    std::filesystem::rename(path, saved);
    BOOST_CHECK(!verify());
    BOOST_CHECK(!std::filesystem::exists(path));
    std::filesystem::copy_file(root / ".anof/invite.key", path);
    BOOST_CHECK(!verify());
    std::filesystem::resize_file(path, 7);
    BOOST_CHECK(!verify());
    std::filesystem::rename(saved, path);
    BOOST_REQUIRE(verify());
    BOOST_REQUIRE(lease.publishFormat());
    BOOST_REQUIRE(lease.clearPending());
    auto check = take(makeSqliteInstanceMaintenance({ bootstrapBudget, {} }));
    BOOST_REQUIRE(check->verify(lease.lease()));
    std::filesystem::rename(path, saved);
    BOOST_CHECK(!check->verify(lease.lease()));
    BOOST_CHECK(!std::filesystem::exists(path));
}
// 原件、规范化备份、恢复历史各自有不同的材料约束。独立连接检查真实数据库及文件字节。
BOOST_FIXTURE_TEST_CASE(share_backup_restore_and_fsck, Case) {
    for (bool encrypted : { false, true }) {
        struct TestKey {
            std::filesystem::path path;
            ~TestKey() {
                if (!path.empty()) {
                    std::error_code ignored;
                    std::filesystem::remove(path, ignored);
                }
            }
        } key;
        auto keys = take(crypto::makeSodiumContentKeyStore());
        if (encrypted) {
            auto pattern = (std::filesystem::path(std::getenv("HOME")) / "anof-share-XXXXXX").string();
            system::detail::OwnedFd file(::mkstemp(pattern.data()));
            BOOST_REQUIRE(file.get() >= 0);
            key.path = pattern;
            std::array<unsigned char, 32> random{};
            BOOST_REQUIRE_EQUAL(::getrandom(random.data(), random.size(), 0), 32);
            BOOST_REQUIRE_EQUAL(::write(file.get(), random.data(), random.size()), 32);
            backend.configuration = { ContentFormat::XChaCha20Poly1305V1, key.path };
            auto loaded = keys->load(backend.configuration, { backend.fixture->root }, {});
            BOOST_REQUIRE(std::holds_alternative<std::unique_ptr<ContentProtection>>(loaded));
            backend.binding = std::get<std::unique_ptr<ContentProtection>>(loaded)->binding();
            store.reset();
            root = take(backend.reset(sample.owner, sample.node, clock.now()));
            store = take(backend.connect());
        }

        auto instance = bootstrapSeed().identity.instanceId;
        auto password = take(PasswordInput::parse("sharing-fixture"));
        auto hasher = take(crypto::makeSodiumPasswordHasher({ { 8192, 1, 1 }, bootstrapBudget }));
        auto live = link('1'), expired = link('2'), revoked = link('3'), deleted = link('4');
        live.info.passwordProtected = true;
        live.credentials.password = take(hasher->hash(password));
        live.info.createdAt = std::chrono::time_point_cast<std::chrono::microseconds>(std::chrono::system_clock::now());
        live.info.expiresAt = live.info.createdAt + std::chrono::hours(24);
        add(live);
        add(expired);
        add(revoked);
        add(deleted);
        {
            auto tx = write();
            auto& repo = dynamic_cast<ShareRepository&>(*tx);
            BOOST_REQUIRE(take(repo.revokeShare(sample.owner, revoked.info.id, request, clock.now())));
            BOOST_REQUIRE(repo.deleteShare(sample.owner, deleted.info.id, request, clock.now()));
            BOOST_REQUIRE(tx->commit());
        }
        store.reset();
        store = take(backend.connect());
        {
            auto tx = take(store->beginRead());
            auto& view = dynamic_cast<ShareReader&>(*tx);
            auto c = take(view.credentials(live.info.id));
            BOOST_REQUIRE(c && c->password);
            tx.reset();
            BOOST_REQUIRE(take(hasher->verify(password, *c->password)));
        }
        store.reset();
        auto& source = *backend.fixture;
        DeletionFixture temp;
        std::atomic<bool> cancelled{ false };
        MaintenanceContext call{ bootstrapId<OperationId>(11), cancelled };
        auto content = std::get<std::unique_ptr<ContentProtection>>(keys->load(backend.configuration, { source.root }, backend.binding));
        auto access = take(system::makeLinuxOfflineInstanceAccess(*content));
        auto snapshot = take(makeSqliteMetadataSnapshot(*content, bootstrapBudget));
        auto& inspection = dynamic_cast<ShareInspection&>(*snapshot);
        auto lock = access->acquireExisting(call, source.root);
        BOOST_REQUIRE(lock);
        auto& lease = *lock.value();
        BOOST_REQUIRE(inspection.inspectShares(call, lease, *backend.key));
        auto capture = access->captureInspection(call, lease, temp.root);
        BOOST_REQUIRE(capture);
        auto check = take(makeSqliteMetadataInspection(*content));
        auto reader = check->open(call, *capture.value());
        BOOST_REQUIRE(reader);
        auto summary = reader.value()->summary(call);
        BOOST_REQUIRE(summary);
        BOOST_REQUIRE_EQUAL(summary.value().errors.value(), 0);
        reader.value().reset();
        auto target = access->acquireDestination(call, source.root, temp.root / "copy");
        BOOST_REQUIRE(target);
        auto& dest = *target.value();
        BOOST_REQUIRE(snapshot->exportConsistent(call, lease, dest));
        BOOST_CHECK(!inspection.verifyShareBackup(call, dest));
        BOOST_REQUIRE(snapshot->normalizeBackup(call, dest));
        auto verified = snapshot->verifyBackup(call, dest);
        BOOST_REQUIRE(verified);
        BOOST_REQUIRE(inspection.verifyShareBackup(call, dest));
        auto path = dest.staging() / "metadata.sqlite3";
        BOOST_CHECK(!std::filesystem::exists(dest.staging() / "share.key"));
        {
            auto copy = take(SqliteConnection::open(path, {}, SqliteOpenMode::BackupRead));
            BOOST_CHECK_EQUAL(count(*copy, "SELECT count(*) FROM shares WHERE origin=1"), 3);
            BOOST_CHECK_EQUAL(count(*copy, "SELECT count(*) FROM share_credentials"), 0);
            BOOST_CHECK_EQUAL(count(*copy, "SELECT count(*) FROM share_key"), 0);
            BOOST_CHECK_EQUAL(count(*copy, "PRAGMA freelist_count"), 0);
            std::ifstream input(path, std::ios::binary);
            const std::string bytes{ std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>() };
            BOOST_REQUIRE(!bytes.empty());
            auto absent = [&](const auto& secret) { return bytes.find(reinterpret_cast<const char*>(secret.data()), 0, secret.size()) == std::string::npos; };
            BOOST_CHECK(absent(live.credentials.password->view()));
            BOOST_CHECK(absent(live.credentials.digest.bytes));
            BOOST_CHECK(absent(live.credentials.sealed.bytes));
            BOOST_CHECK(absent(backend.key->keyId().bytes));
            BOOST_CHECK(absent(live.token.view()));
        }

        auto files = take(storage::makeLocalMaintenanceFileStore(*content));
        InstanceConfiguration targetConfiguration;
        targetConfiguration.developmentHttp = true;
        targetConfiguration.content = backend.configuration;
        targetConfiguration.sharing.maxActiveSharesTotal = take(InstanceShareLimit::from(37));
        auto configuration = files->writeConfiguration(call, dest, targetConfiguration);
        BOOST_REQUIRE(configuration);
        auto index = files->finishObjectIndex(call, dest);
        BOOST_REQUIRE(index);
        BackupManifest manifest{ kContentBackupFormat, "sqlite", "test", kContentSchemaVersion, kContentInstanceFormat, bootstrapId<BackupId>(15), instance, live.info.createdAt, verified.value(), configuration.value(), index.value(), {} };
        manifest.content = backend.binding;
        BOOST_REQUIRE(files->sealBackup(call, dest, manifest));
        BOOST_REQUIRE(files->publish(call, dest));
        auto backup = files->openBackup(call, dest.target());
        BOOST_REQUIRE(backup);
        // 不能仅检查密钥长度。替换为另一个有效密钥文件时也必须拒绝发布。
        {
            // 失败现场按操作 ID 保留，不能和后面的正常恢复共用暂存目录。
            MaintenanceContext invalidCall{ bootstrapId<OperationId>(12), cancelled };
            auto input = files->openBackup(invalidCall, dest.target());
            BOOST_REQUIRE(input);
            auto other = access->acquireDestination(invalidCall, source.root, temp.root / "wrong-key");
            BOOST_REQUIRE(other);
            auto& invalid = *other.value();
            BOOST_REQUIRE(files->copyBackup(invalidCall, *input.value(), invalid));
            BOOST_REQUIRE(files->writeConfiguration(invalidCall, invalid, targetConfiguration));
            BOOST_REQUIRE(snapshot->prepareRestore(invalidCall, invalid, instance));
            std::filesystem::copy_file(invalid.staging() / "invite.key", invalid.staging() / "share.key",
                                       std::filesystem::copy_options::overwrite_existing);
            BOOST_CHECK(!files->sealRestoredInstance(invalidCall, invalid, instance));
            BOOST_CHECK(!files->publish(invalidCall, invalid));
            BOOST_CHECK(!std::filesystem::exists(invalid.target()));
        }
        auto restored = access->acquireDestination(call, source.root, temp.root / "restored");
        BOOST_REQUIRE(restored);
        auto& output = *restored.value();
        BOOST_REQUIRE(files->copyBackup(call, *backup.value(), output));
        targetConfiguration.sharing.maxActiveSharesTotal = take(InstanceShareLimit::from(48));
        BOOST_REQUIRE(files->writeConfiguration(call, output, targetConfiguration));
        BOOST_REQUIRE(snapshot->prepareRestore(call, output, instance));
        auto stage = system::maintenance::destination(output);
        BOOST_REQUIRE(stage);
        auto newKey = take(system::detail::loadShareKey(stage.value()->stage.get(), instance));
        BOOST_CHECK(newKey->keyId().bytes != backend.key->keyId().bytes);
        BOOST_CHECK(!newKey->reveal(live.info.id, live.credentials.sealed, live.credentials.digest));
        BOOST_REQUIRE(files->sealRestoredInstance(call, output, instance));
        BOOST_CHECK(!std::filesystem::exists(output.target()));
        cancelled = true;
        BOOST_CHECK(!files->publish(call, output));
        BOOST_CHECK(!std::filesystem::exists(output.target()));
        cancelled = false;
        BOOST_REQUIRE(files->publish(call, output));
        std::ifstream configFile(output.target() / ".anof/config.toml");
        const std::string configText{ std::istreambuf_iterator<char>(configFile), {} };
        BOOST_CHECK_EQUAL(take(config::detail::parseConfiguration(configText, true, true)).sharing.maxActiveSharesTotal.value(), 48);
        auto copy = take(openSqliteDatabase(output.target() / ".anof/metadata.sqlite3"));
        BOOST_REQUIRE(sqlite::detail::verifyShares(*copy, *newKey, bootstrapBudget));
        BOOST_CHECK_EQUAL(count(*copy, "SELECT count(*) FROM shares WHERE origin=2"), 3);
        BOOST_CHECK_EQUAL(count(*copy, "SELECT count(*) FROM shares WHERE protected=1 AND reason=3"), 1);
        BOOST_CHECK_EQUAL(count(*copy, "SELECT count(*) FROM shares WHERE reason=2 AND invalid_at=expires_at"), 1);
        BOOST_CHECK_EQUAL(count(*copy, "SELECT count(*) FROM shares WHERE reason=1"), 1);
        BOOST_CHECK_EQUAL(count(*copy, "SELECT count(*) FROM share_credentials"), 0);
        {
            auto reopened = take(openSqliteMetadataStore(output.target() / ".anof/metadata.sqlite3", { bootstrapBudget, {} }));
            auto read = take(reopened->beginRead());
            auto& history = dynamic_cast<ShareReader&>(*read);
            BOOST_CHECK_EQUAL(take(history.shareCounts(sample.owner, clock.now())).total.value(), 0);
            BOOST_CHECK_EQUAL(take(history.listShares(sample.owner, take(PageSize::from(10)), {})).items.size(), 3U);
            BOOST_CHECK(!take(history.credentials(live.info.id)));
            rejected(history.resolve(live.info.id, sample.node, live.info.createdAt), ErrorCode::NotFound);
        }
        BOOST_CHECK_EQUAL(count(*db(), "SELECT count(*) FROM share_credentials"), 3);
        BOOST_REQUIRE(inspection.inspectShares(call, lease, *backend.key));
        auto raw = db();
        BOOST_CHECK(!raw->execute("UPDATE share_credentials SET digest=randomblob(32)"));
        BOOST_REQUIRE_EQUAL(sqlite3_db_config(raw->handle(), SQLITE_DBCONFIG_ENABLE_TRIGGER, 0, nullptr), SQLITE_OK);
        BOOST_REQUIRE(raw->execute("UPDATE share_credentials SET digest=randomblob(32)"));
        BOOST_REQUIRE(verifySqliteSchema(*raw));
        BOOST_CHECK(!sqlite::detail::verifyShares(*raw, *backend.key, bootstrapBudget));
        BOOST_CHECK(!inspection.inspectShares(call, lease, *backend.key));
        raw.reset();
        auto damaged = access->captureInspection(call, lease, temp.root);
        BOOST_REQUIRE(damaged);
        auto invalid = check->open(call, *damaged.value());
        BOOST_REQUIRE(invalid);
        auto report = invalid.value()->summary(call);
        BOOST_REQUIRE(report);
        BOOST_CHECK_GT(report.value().errors.value(), 0);
    }
}
}  // namespace anof::testing

namespace anof::testing {
// 备份时已经到期的记录即使在恢复时回拨也按原时刻失效，其他历史不得早于创建时间。
BOOST_FIXTURE_TEST_CASE(share_restore_clock_rollback, Case) {
    auto early = link('1'), late = link('2');
    late.info.expiresAt += std::chrono::hours(24);
    add(early);
    add(late);
    auto raw = db();
    bool active = false;
    SqliteTransactionContext tx(*raw, active);
    BOOST_REQUIRE(tx.begin());
    BOOST_REQUIRE(raw->execute("UPDATE shares SET origin=1;DELETE FROM share_credentials"));
    std::atomic<bool> cancelled{ false };
    BOOST_REQUIRE(sqlite::detail::restoreShares(tx, early.info.expiresAt, clock.now() - std::chrono::hours(1), cancelled));
    BOOST_REQUIRE(tx.commit());
    BOOST_CHECK_EQUAL(count(*raw, "SELECT count(*) FROM shares WHERE reason=2 AND invalid_at=expires_at"), 1);
    BOOST_CHECK_EQUAL(count(*raw, "SELECT count(*) FROM shares WHERE reason=3 AND invalid_at=created_at"), 1);
}
// 成员不能通过公共空间、空间根或别人的私有目录创建分享。各项失败都不能留下凭据或审计。
BOOST_FIXTURE_TEST_CASE(share_rejects_invalid_scope_and_mixed_batch, Case) {
    auto a = link('1'), b = link('2');
    for (auto id : { root, bootstrapId<NodeId>(5), bootstrapId<NodeId>(6) }) {
        auto invalid = a.info;
        invalid.node = id;
        invalid.name = "";
        auto tx = write();
        rejected(dynamic_cast<ShareRepository&>(*tx).createShare(invalid, a.credentials, {}, request), ErrorCode::NotFound);
        BOOST_CHECK(!tx->commit());
    }
    add(a);
    add(b);
    for (auto id : { a.info.id, sharingId<ShareId>('f'), b.info.id }) {
        auto tx = write();
        auto result = dynamic_cast<ShareRepository&>(*tx).revokeShare(sample.owner, id, request, clock.now());
        if (id == sharingId<ShareId>('f')) {
            rejected(result, ErrorCode::NotFound);
            BOOST_CHECK(!tx->commit());
        } else {
            BOOST_REQUIRE(result && result.value());
            BOOST_REQUIRE(tx->commit());
        }
    }
    auto raw = db();
    BOOST_CHECK_EQUAL(count(*raw, "SELECT count(*) FROM share_audit_events WHERE action='share_revoked'"), 2);
    BOOST_CHECK_EQUAL(count(*raw, "SELECT count(*) FROM shares WHERE reason=1"), 2);
}
}  // namespace anof::testing
namespace anof::testing {
// 同一快照读取管理员概况。禁用账户仍在册并占活动名额，注销受理后两项同时减少。
BOOST_FIXTURE_TEST_CASE(share_overview_snapshot_and_indexes, Case) {
    auto l = link('1');
    add(l);
    BOOST_REQUIRE(backend.setOwnerEnabled(false));
    auto read = take(store->beginRead());
    auto overview = [&](std::int64_t users, std::int64_t shares) {
        auto settings = take(read->settings().get());
        BOOST_REQUIRE(settings);
        BOOST_CHECK_GT(settings->maxUsers.value(), 0);
        BOOST_CHECK_EQUAL(take(read->users().countUsers()).value(), users);
        BOOST_CHECK_EQUAL(take(dynamic_cast<ShareReader&>(*read).shareCounts(sample.owner, clock.now())).total.value(), shares);
    };
    overview(2, 1);
    BOOST_REQUIRE(backend.setOwnerEnabled(true));
    auto writer = take(backend.connect());
    auto tx = take(writer->beginWrite());
    auto& t = dynamic_cast<AccountDeletionTransaction&>(*tx);
    BOOST_REQUIRE(t.deletions().accept({ sample.owner, take(Revision::from(3)), bootstrapId<UserId>(2), request, clock.now() }));
    BOOST_REQUIRE(tx->commit());
    overview(2, 1);
    read.reset();
    read = take(store->beginRead());
    overview(1, 0);
    auto raw = db();
    auto plan = [&](const std::string& statement, const std::string& index) {
        auto q = take(SqliteStatement::prepare(*raw, "EXPLAIN QUERY PLAN " + statement));
        std::string detail;
        while (take(q->step())) detail += take(q->text(3));
        BOOST_CHECK_MESSAGE(detail.find(index) != std::string::npos, detail);
    };
    plan("SELECT count(*) FROM users WHERE lifecycle=0", "users_registered");
    plan("SELECT count(*) FROM shares WHERE owner=?1 AND reason IS NULL AND expires_at>?2", "shares_active_owner");
    plan("SELECT count(*) FROM shares WHERE reason IS NULL AND expires_at>?1", "shares_expiry");
    plan("SELECT id FROM shares WHERE owner=?1 ORDER BY created_at DESC,id LIMIT 2", "shares_owner_page");
    plan("SELECT id FROM shares WHERE node_id=?1 AND reason IS NULL", "shares_node");
    plan("SELECT id FROM shares WHERE invalid_at<=?1 ORDER BY invalid_at,id LIMIT 100", "shares_history");
}
}  // namespace anof::testing
