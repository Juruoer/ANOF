// 贯通实例密钥、内容文件和版本索引，验证确认、清理、发布及离线恢复。

#define BOOST_TEST_MODULE SqliteContent
#include <anof/application/maintenance/InitializeInstance.h>
#include <anof/application/ports/ActivityRepository.h>
#include <anof/application/ports/ContentMaintenance.h>
#include <anof/application/ports/ContentPatchCleanup.h>
#include <anof/application/transfer/ContentTransfer.h>
#include <anof/domain/transfer/PreviewInput.h>
#include <anof/domain/transfer/PreviewProbe.h>
#include <anof/infrastructure/config/TomlInstanceConfiguration.h>
#include <anof/infrastructure/crypto/SodiumContentKeyStore.h>
#include <anof/infrastructure/persistence/sqlite/SqliteAuditRetention.h>
#include <anof/infrastructure/persistence/sqlite/SqliteInstanceMaintenance.h>
#include <anof/infrastructure/persistence/sqlite/SqliteMetadataInspection.h>
#include <anof/infrastructure/persistence/sqlite/SqliteMetadataRepair.h>
#include <anof/infrastructure/persistence/sqlite/SqliteMetadataSnapshot.h>
#include <anof/infrastructure/persistence/sqlite/SqliteOfflineUserLimit.h>
#include <anof/infrastructure/persistence/sqlite/SqliteStatement.h>
#include <anof/infrastructure/persistence/sqlite/tests/BootstrapFixture.h>
#include <anof/infrastructure/storage/local/LocalContentFileStore.h>
#include <anof/infrastructure/storage/local/LocalMaintenanceFileStore.h>
#include <anof/infrastructure/storage/local/LocalTransferFileStore.h>
#include <anof/infrastructure/storage/local/internal/ContentIO.h>
#include <anof/infrastructure/system/LinuxInstanceInitializer.h>
#include <anof/infrastructure/system/LinuxInstanceLock.h>
#include <anof/infrastructure/system/LinuxOfflineInstanceAccess.h>
#include <anof/infrastructure/system/LinuxShareKeyStore.h>
#include <anof/infrastructure/system/internal/InitializationFiles.h>
#include <sodium.h>
#include <sqlite3.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>

#include <fstream>
#include <thread>
#include <vector>

namespace anof::infrastructure::sqlite::testing {
namespace {
template <class T>
T take(ContentResult<T> r) {
    if (std::holds_alternative<ContentError>(r)) BOOST_FAIL("content error " << int(std::get<ContentError>(r)));
    return std::get<T>(std::move(r));
}
template <class T>
T take(Result<T> r) {
    if (!r) BOOST_FAIL("error " << int(r.error().code));
    return std::move(r).value();
}
template <class T>
T init(InitResult<T> r) {
    if (!r) BOOST_FAIL("init error " << int(r.error().code) << " at " << int(r.error().stage));
    return std::move(r).value();
}
namespace fs = std::filesystem;
/// 为实例、外部密钥和备份保留独立的临时目录。
struct Directory {
    fs::path path;
    explicit Directory(fs::path parent) {
        auto name = (parent / "anof-content-XXXXXX").string();
        BOOST_REQUIRE(::mkdtemp(name.data()));
        path = name;
    }
    ~Directory() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};
/// 创建真实明文或加密实例，重开时重新取得租约并核验绑定。
struct Fixture {
    Directory home{ std::getenv("HOME") }, instance{ "/tmp" };
    fs::path root = instance.path;
    InstanceConfiguration cfg;
    BootstrapSeed seed = bootstrapSeed();
    std::unique_ptr<ContentKeyStore> keys = take(crypto::makeSodiumContentKeyStore());
    std::unique_ptr<ContentBindingReader> bindings = take(makeSqliteContentBindingReader());
    std::unique_ptr<ProtectedInstance> owner;
    std::unique_ptr<DeletionListingStore> db;
    std::unique_ptr<ContentFileStore> files;
    fs::path key(const char* name) {
        auto path = home.path / name;
        system::detail::OwnedFd fd(::open(path.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0600));
        std::array<unsigned char, 32> data{};
        randombytes_buf(data.data(), data.size());
        BOOST_REQUIRE_EQUAL(::write(fd.get(), data.data(), data.size()), 32);
        sodium_memzero(data.data(), data.size());
        return path;
    }
    explicit Fixture(bool encrypted = true, InstanceConfiguration settings = {}) : cfg(std::move(settings)) {
        cfg.developmentHttp = true;
        seed.quotas.privateSpace.bytes = ByteCount::from(50000000).value();
        if (encrypted) cfg.content = { ContentFormat::XChaCha20Poly1305V1, key("key") };
        seed.identity.content = take(keys->load(cfg.content, { root }, {}))->binding();
        auto initializer = init(system::makeLinuxContentInitializer(cfg));
        auto lease = init(initializer->create(root, seed.identity));
        BOOST_REQUIRE(lease->writeConfiguration(cfg));
        auto boot = init(makeSqliteContentBootstrap({ bootstrapBudget, {} }));
        BOOST_REQUIRE(!boot->verifyComplete(lease->lease(), seed.identity));
        init(boot->createCurrent(lease->lease(), { copyBootstrapSeed(seed), ByteCount::from(100000000).value() }));
        lease.reset();
        initializer = init(system::makeLinuxContentInitializer());
        lease = init(initializer->openPending(root));
        BOOST_REQUIRE(init(boot->verifyComplete(lease->lease(), seed.identity)).identity.content == seed.identity.content);
        BOOST_REQUIRE(lease->publishFormat());
        lease.reset();
        lease = init(initializer->openPending(root));
        BOOST_REQUIRE(lease->publishFormat());
        lease.reset();
        auto finished = init(FinishInitialization(*initializer, *boot).execute(root));
        BOOST_REQUIRE(finished.identity.content == seed.identity.content);
        BOOST_REQUIRE(!fs::exists(root / ".anof/initialization.pending"));
        auto lock = take(take(system::makeLinuxInstanceLockProvider())->acquire(root));
        auto config = take(take(config::makeTomlContentConfigurationLoader())->load(*lock));
        owner = std::make_unique<ProtectedInstance>(take(protectInstance(std::move(lock), config, *bindings, *keys)));
        BOOST_REQUIRE(openSqliteDatabase(root / ".anof/metadata.sqlite3"));
        reopen();
        files = take(take(storage::makeLocalContentFileFactory())->open(*owner->lease, *owner->protection));
    }
    /// 按生产顺序重新读取配置和密钥，避免沿用原连接的缓存。
    void reopen() {
        db.reset();
        db = take(openSqliteContentStore(*owner->lease, *owner->protection, { bootstrapBudget, {} }));
    }
};
// 即使实例为空也要核对当前格式与内容绑定。
BOOST_AUTO_TEST_CASE(current_formats_and_empty_instance_binding) {
    for (bool encrypted : { false, true }) {
        Fixture f(encrypted);
        auto read = take(f.db->beginTransferRead());
        BOOST_CHECK(take(dynamic_cast<ContentReader&>(*read).contentBinding()) == f.seed.identity.content);
        BOOST_REQUIRE(take(makeSqliteInstanceMaintenance(*f.owner->protection, { bootstrapBudget, {} }))->verify(*f.owner->lease));
        auto other = f.cfg.content;
        other.keyFile = f.key("other");
        BOOST_CHECK(std::holds_alternative<ContentError>(f.keys->load(other, { f.root }, f.seed.identity.content)));
    }
}

template <class T>
T maintained(MaintenanceResult<T> result) {
    if (!result) BOOST_FAIL("maintenance error " << int(result.error().code) << " stage " << int(result.error().stage));
    return std::move(result).value();
}
// 两种内容模式均能重开用户上限，只有实际变更才留下审计。
BOOST_AUTO_TEST_CASE(offline_user_limit_reopens_with_bound_keys_and_audits_only_changes) {
    for (bool encrypted : { false, true }) {
        Fixture f(encrypted);
        f.files.reset();
        f.db.reset();
        std::atomic<bool> cancelled{ false };
        MaintenanceContext call{ bootstrapId<OperationId>(11), cancelled };
        const SqliteMaintenanceOptions options{ bootstrapBudget, {} };
        const auto target = take(UserLimit::from(21));
        {
            auto limits = take(makeSqliteOfflineUserLimit(*f.owner->protection, options));
            auto& lease = *f.owner->lease;
            auto before = maintained(limits->read(call, lease));
            BOOST_CHECK(before.limit == f.seed.maxUsers);
            BOOST_CHECK_EQUAL(before.occupied.value(), 1);
            auto result = maintained(limits->set(call, lease, target));
            BOOST_CHECK(result.changed && result.current.limit == target && result.current.occupied == before.occupied);
            BOOST_CHECK(!maintained(limits->set(call, lease, target)).changed);
        }
        f.owner.reset();
        auto lock = take(take(system::makeLinuxInstanceLockProvider())->acquire(f.root));
        auto cfg = take(take(config::makeTomlContentConfigurationLoader())->load(*lock));
        auto owner = take(protectInstance(std::move(lock), cfg, *f.bindings, *f.keys));
        auto limits = take(makeSqliteOfflineUserLimit(*owner.protection, options));
        BOOST_CHECK(maintained(limits->read(call, *owner.lease)).limit == target);
        auto db = take(openSqliteDatabase(f.root / ".anof/metadata.sqlite3"));
        auto audit = take(SqliteStatement::prepare(*db,
                                                   "SELECT operation_id,actor,old_limit,new_limit,(SELECT revision FROM instance_settings) FROM user_limit_audit_events"));
        BOOST_REQUIRE(take(audit->step()));
        BOOST_CHECK_EQUAL(take(audit->text(0)), call.operationId.toString());
        BOOST_CHECK_EQUAL(take(audit->text(1)), "local_operator");
        BOOST_CHECK_EQUAL(take(audit->integer(2)), f.seed.maxUsers.value());
        BOOST_CHECK_EQUAL(take(audit->integer(3)), target.value());
        BOOST_CHECK_EQUAL(take(audit->integer(4)), 2);
        BOOST_CHECK(!take(audit->step()));
    }
}

// 查询和修改前都须重新核对内容及邀请密钥，拒绝换钥。
BOOST_AUTO_TEST_CASE(offline_user_limit_rechecks_content_and_invite_keys_before_read_or_write) {
    for (bool encrypted : { false, true }) {
        Fixture f(encrypted);
        f.files.reset();
        f.db.reset();
        std::atomic<bool> cancelled{ false };
        MaintenanceContext call{ bootstrapId<OperationId>(11), cancelled };
        auto& lease = *f.owner->lease;
        auto reject = [&](OfflineUserLimit& limits) {
            auto read = limits.read(call, lease);
            BOOST_REQUIRE(!read);
            BOOST_CHECK(read.error().code == MaintenanceError::IntegrityError);
            auto write = limits.set(call, lease, take(UserLimit::from(21)));
            BOOST_REQUIRE(!write);
            BOOST_CHECK(write.error().code == MaintenanceError::IntegrityError);
            BOOST_CHECK(write.error().outcome == MaintenanceOutcome::NotStarted);
        };
        ContentConfiguration other{ ContentFormat::XChaCha20Poly1305V1, f.key("other") };
        auto wrong = take(f.keys->load(other, { f.root }, {}));
        reject(*take(makeSqliteOfflineUserLimit(*wrong, { bootstrapBudget, {} })));
        if (encrypted) reject(*take(makeSqliteOfflineUserLimit({ bootstrapBudget, {} })));

        auto limits = take(makeSqliteOfflineUserLimit(*f.owner->protection, { bootstrapBudget, {} }));
        BOOST_REQUIRE(limits->read(call, lease));
        const auto invite = f.root / ".anof/invite.key";
        auto saved = f.root / "saved";
        fs::rename(invite, saved);
        fs::copy_file(other.keyFile, invite);
        reject(*limits);
        fs::rename(saved, invite);
        BOOST_CHECK(maintained(limits->read(call, lease)).limit == f.seed.maxUsers);
        auto db = take(openSqliteDatabase(f.root / ".anof/metadata.sqlite3"));
        auto row = take(SqliteStatement::prepare(*db, "SELECT revision,(SELECT count(*) FROM user_limit_audit_events) FROM instance_settings"));
        BOOST_REQUIRE(take(row->step()));
        BOOST_CHECK_EQUAL(take(row->integer(0)), 1);
        BOOST_CHECK_EQUAL(take(row->integer(1)), 0);
    }
}

UploadOffset offset(std::int64_t n) { return UploadOffset::from(n).value(); }
Sha256 digest(const std::string& bytes) {
    std::array<unsigned char, 32> hash{};
    crypto_hash_sha256(hash.data(), reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size());
    return Sha256(hash);
}
std::string readFile(fs::path path) {
    std::ifstream file(path, std::ios::binary);
    BOOST_REQUIRE(file);
    return { std::istreambuf_iterator<char>(file), {} };
}
// 完整初始化、续作和重启都保留显式配置，缺省下载值独立于上传。
BOOST_AUTO_TEST_CASE(download_limits_survive_initialization_and_restart) {
    for (bool custom : { false, true }) {
        InstanceConfiguration settings;
        if (custom) {
            settings.transferPolicy.instanceDownloads = take(TransferCount::from(5));
            settings.transferPolicy.downloadsPerUser = take(TransferCount::from(2));
            settings.sharing.maxConcurrentAnonymousDownloads = take(TransferCount::from(2));
        }
        Fixture f(false, settings);
        auto path = f.root / ".anof/config.toml";
        auto text = readFile(path);
        for (auto line : { custom ? "max_concurrent_downloads_total = 5" : "max_concurrent_downloads_total = 8",
                           custom ? "default_concurrent_downloads = 2" : "default_concurrent_downloads = 4",
                           custom ? "max_concurrent_anonymous_downloads = 2" : "max_concurrent_anonymous_downloads = 3" })
            BOOST_CHECK(text.find(std::string(line) + "\n") != std::string::npos);
        f.files.reset();
        f.db.reset();
        f.owner.reset();
        auto lock = take(take(system::makeLinuxInstanceLockProvider())->acquire(f.root));
        auto cfg = take(take(config::makeTomlContentConfigurationLoader())->load(*lock));
        BOOST_CHECK_EQUAL(cfg.transferPolicy.instanceDownloads.value(), custom ? 5 : 8);
        BOOST_CHECK_EQUAL(cfg.transferPolicy.downloadsPerUser.value(), custom ? 2 : 4);
        BOOST_CHECK_EQUAL(cfg.sharing.maxConcurrentAnonymousDownloads.value(), custom ? 2 : 3);
        BOOST_CHECK_EQUAL(cfg.sharing.maxAnonymousDownloadRateKibS.value(), 1024);
        BOOST_CHECK_EQUAL(cfg.transferPolicy.instanceMax.value(), 5);
        BOOST_CHECK_EQUAL(cfg.transferPolicy.defaultUploads.value(), 2);
        f.owner = std::make_unique<ProtectedInstance>(take(protectInstance(std::move(lock), cfg, *f.bindings, *f.keys)));
        f.reopen();
        BOOST_CHECK(readFile(path) == text);
    }
}
/// 组合单个上传的文件、数据库和原文样本，让测试能在各确认边界中断。
struct Pipeline : Fixture {
    UtcTime now = seed.createdAt;
    UploadId id = bootstrapId<UploadId>(8);
    BlobId blob = bootstrapId<BlobId>(9);
    NodeId node = bootstrapId<NodeId>(10);
    ContentDescriptor desc;
    ContentCharge charge;
    UploadTarget target{ seed.privateRootId, "test" };
    Upload u{ id,
              seed.adminUserId,
              bootstrapId<OperationId>(14),
              { seed.privateSpaceId, target, desc.length, {} },
              target,
              {},
              UploadState::Creating,
              {},
              {},
              {},
              StagingLocation::Temporary,
              {},
              now,
              now,
              uploadExpiry(now, now).value(),
              {},
              {} };
    QuotaDelta quota{ ByteCount::from(desc.length.value()).value(), NodeCount::from(1).value() };
    QuotaScope scope = SpaceQuota{ seed.privateSpaceId };
    std::string data;
    VersionWindow empty{ desc.id, 0, {} };
    // 分享源由普通成员持有，以便在副本提交后通过注销事务清除原件。
    void prepareMember(DriveTransaction& tx) {
        const auto member = bootstrapId<UserId>(8);
        const auto space = bootstrapId<SpaceId>(9);
        const auto memberRoot = bootstrapId<NodeId>(7);
        const auto folder = bootstrapId<NodeId>(8);
        BOOST_REQUIRE(tx.users().insert({ { member, take(LoginName::parse("owner")), take(DisplayName::parse("Owner")), UserRole::Member, true, {}, {}, now, now },
                                          bootstrapSeed().encodedPassword,
                                          {} }));
        BOOST_REQUIRE(tx.spaces().insert({ space, SpaceKind::Private, member, memberRoot }));
        BOOST_REQUIRE(tx.nodes().insertRoot({ memberRoot, space, member, now }));
        take(tx.nodes().insertDirectory({ folder, space, memberRoot, "folder", member, now }));
        take(tx.nodes().insertDirectory({ bootstrapId<NodeId>(9), space, folder, "empty", member, now }));
        scope = SpaceQuota{ space };
        auto limit = seed.quotas.privateSpace;
        auto nodes = take(NodeCount::from(3));
        BOOST_REQUIRE(tx.quotas().insert(scope, { { limit, { {}, nodes }, {} }, {} }));
        BOOST_REQUIRE(tx.quotas().insert(PublicContributionQuota{ seed.publicSpaceId, member }, { { limit, {}, {} }, {} }));
        BOOST_REQUIRE(tx.nodeAccounting().chargeUsed(nodes));
        u.userId = member;
        u.original.spaceId = space;
        u.original.target.parentId = u.target.parentId = folder;
    }

    enum class Source { Administrator,
                        Member };
    Pipeline(bool encrypted, std::int64_t size, std::optional<Sha256> expected = {}, Source source = Source::Administrator)
        : Fixture(encrypted),
          desc{ take(take(crypto::makeSodiumContentIdGenerator())->contentId()), cfg.content.format,
                FileLength::from(size).value() },
          charge(take(contentCharge(desc.format, desc.length))),
          data(static_cast<std::size_t>(size), 'x') {
        for (std::size_t i = 0; i < data.size(); ++i) data[i] = char('A' + i % 23);
        u.original.expectedSha256 = expected;
        u.deadline = makeUploadDeadline(now, {}).value();
        auto tx = take(db->beginDriveWrite());
        if (source == Source::Member) prepareMember(*tx);
        BOOST_REQUIRE(tx->uploads().insert(u));
        BOOST_REQUIRE(dynamic_cast<ContentRepository&>(*tx).registerContent(id, desc));
        BOOST_REQUIRE(tx->storage().reserve(charge.reservation));
        BOOST_REQUIRE(tx->nodeAccounting().reserve(quota.nodes));
        BOOST_REQUIRE(tx->quotas().reserve(scope, quota));
        BOOST_REQUIRE(tx->commit());
        take(files->createContent(id, desc));
        advance(UploadState::Open);
    }
    void replace(DriveTransaction& tx, Upload next) {
        next.generation = u.generation.add(1).value();
        BOOST_REQUIRE(tx.uploads().replace(id, { u.state, u.generation, u.durableOffset }, next));
        BOOST_REQUIRE(tx.commit());
        u = next;
    }
    void advance(UploadState state) {
        auto next = u;
        next.state = state;
        replace(*take(db->beginDriveWrite()), next);
    }
    /// 通过新快照取得数据库已确认的进度，不采信临时文件长度。
    ContentCheckpoint point() {
        auto read = take(db->beginTransferRead());
        return take(dynamic_cast<ContentReader&>(*read).checkpoint(id));
    }
    /// 只取本次读取需要的持久版本窗口。
    VersionWindow window(VersionRange range) {
        auto read = take(db->beginTransferRead());
        return take(dynamic_cast<ContentReader&>(*read).versions(desc.id, range));
    }
    /// 同步候选后立即关闭句柄，模拟无法执行原地清理的路径。
    ContentPatch patch(std::int64_t end) {
        std::unique_ptr<ContentFile> handle;
        return patch(end, handle);
    }
    /// 同步候选并保留追加句柄，供明确提交后消费回执。
    ContentPatch patch(std::int64_t end, std::unique_ptr<ContentFile>& file) {
        auto p = point();
        auto old = p.slot == TailSlot::None ? empty : window({ p.confirmed.value() / kContentBlockBytes, 1 });
        file = take(files->openContent(TemporaryFile{ id }, p, ContentAccess::Append, old));
        BOOST_REQUIRE(dynamic_cast<ContentAppendFile*>(file.get()));
        for (auto i = p.confirmed.value(); i < end;) {
            TransferBlock b;
            b.size = static_cast<std::size_t>(std::min<std::int64_t>(kTransferBlockBytes, end - i));
            std::copy_n(data.data() + i, b.size, b.bytes.data());
            take(file->write(offset(i), b));
            i += static_cast<std::int64_t>(b.size);
        }
        return take(file->syncPatch(u.generation));
    }
    /// 同时提交版本和上传进度，回滚分支用重复确认触发事务失败。
    void confirm(const ContentPatch& change, bool rollback = false) {
        auto tx = take(db->beginDriveWrite());
        auto& content = dynamic_cast<ContentRepository&>(*tx);
        BOOST_REQUIRE(content.confirmPatch(id, change));
        if (rollback) {
            BOOST_REQUIRE(!content.confirmPatch(id, change));
            BOOST_REQUIRE(!tx->commit());
            return;
        }
        auto next = u;
        next.durableOffset = change.end;
        replace(*tx, next);
    }
    /// 从实际提交后的新快照组装回执，保留文件句柄。
    CommittedContentPatch commitPatch(std::int64_t end, std::unique_ptr<ContentFile>& file) {
        auto change = patch(end, file);
        confirm(change);
        return { id, u.generation, point(), change.changed };
    }
    void read(ContentFile& file, const ContentCheckpoint& p, std::int64_t first = 0, std::int64_t last = -1) {
        if (last < 0) last = p.confirmed.value();
        for (auto at = first; at < last;) {
            auto n = static_cast<std::size_t>(std::min<std::int64_t>(kTransferBlockBytes, last - at));
            TransferBlock out;
            take(file.read(offset(at), n, window(take(contentRange(p, offset(at), n))), out));
            BOOST_REQUIRE_EQUAL(out.size, n);
            BOOST_REQUIRE(std::equal(out.bytes.begin(), out.bytes.begin() + static_cast<std::ptrdiff_t>(n), data.begin() + at));
            at += static_cast<std::int64_t>(n);
        }
    }
    /// 重新打开并验证已确认前缀后才允许截断或清理旧槽。
    void recover() {
        reopen();
        auto p = point();
        auto file = take(files->openContent(TemporaryFile{ id }, p, ContentAccess::Recover, empty));
        read(*file, p);
        take(file->reconcileAndSync());
    }
    /// 把上传推进到对象发布意图已保存的阶段。
    void beginPublication() {
        advance(UploadState::Verifying);
        auto p = point();
        auto hash = digest(data);
        for (int i = 0; i < 2; ++i) {
            auto file = take(files->openContent(TemporaryFile{ id }, p, ContentAccess::Verify, empty));
            read(*file, p);
            take(file->sealAndSync(hash));
            file.reset();
            if (i == 0) recover();
        }
        auto tx = take(db->beginDriveWrite());
        BOOST_REQUIRE(dynamic_cast<ContentRepository&>(*tx).confirmSeal(id, u.generation, hash));
        auto next = u;
        next.state = UploadState::Ready;
        next.actualSha256 = hash;
        replace(*tx, next);
        next = u;
        next.state = UploadState::Committing;
        next.pendingBlobId = blob;
        replace(*take(db->beginDriveWrite()), next);
    }
    Blob publish() {
        beginPublication();
        auto p = point();
        auto hash = digest(data);
        take(files->publishContent(id, blob, p));
        take(files->syncPublishedContent(id, blob, p));
        BOOST_REQUIRE(std::holds_alternative<ContentError>(files->publishContent(id, blob, p)));
        Blob b{ blob, desc.length, hash, desc.format, desc.id };
        auto tx = take(db->beginDriveWrite());
        BOOST_REQUIRE(tx->blobs().insert({ b, BlobState::Available, now, now, {}, {}, {}, charge.retained, {} }));
        BOOST_REQUIRE(dynamic_cast<ContentRepository&>(*tx).publishContent(id, u.generation, blob));
        BOOST_REQUIRE(publishContentReservation(tx->storage(), desc));
        BOOST_REQUIRE(tx->nodeAccounting().commitReservation(quota.nodes));
        BOOST_REQUIRE(tx->quotas().commitReservation(scope, quota));
        BOOST_REQUIRE(tx->nodes().insertFile({ { node, u.original.spaceId, u.target.parentId, u.target.name, u.userId, now }, blob }));
        BOOST_REQUIRE(tx->nodes().advanceRevision(u.target.parentId, Revision{}, now));
        BOOST_REQUIRE(tx->transferAudit().append({ TransferEventKind::Publish, seed.requestId, u.userId, id, now, {} }));
        auto next = u;
        next.state = UploadState::Completed;
        next.location = StagingLocation::Object;
        next.resultNodeId = node;
        next.terminalAt = now;
        next.forgetAfter = now + std::chrono::hours(24);
        replace(*tx, next);
        tx.reset();
        reopen();
        BOOST_REQUIRE(point().seal == hash);
        auto statistics = take(take(db->beginDriveRead())->storage().get());
        BOOST_CHECK(statistics.retained == charge.retained && !statistics.reserved.value());
        return b;
    }
};
/// 借用真实上传实例的快照，读取与文件层共享绑定的物理计量。
StorageComposition composition(Pipeline& f) {
    auto read = take(f.db->beginRead());
    return take(dynamic_cast<ActivityReader&>(*read).storageComposition(f.now, {}));
}
BOOST_AUTO_TEST_CASE(storage_tracks_real_plain_and_encrypted_contents) {
    for (bool encrypted : { false, true }) {
        auto confirm = [](Pipeline& upload, std::int64_t end) {
            std::unique_ptr<ContentFile> handle;
            auto receipt = upload.commitPatch(end, handle);
            take(dynamic_cast<ContentAppendFile&>(*handle).finishCommittedPatch(receipt));
        };
        Pipeline f(encrypted, 10);
        confirm(f, 4);
        auto progress = composition(f);
        BOOST_CHECK_EQUAL(progress.uploads.active.value(), 1);
        BOOST_CHECK_EQUAL(progress.uploads.confirmed.value(), 4);
        BOOST_CHECK_EQUAL(progress.uploads.unwritten.value(), 6);
        BOOST_CHECK_EQUAL(progress.ledger.reserved.value(), encrypted ? 299 : 10);
        BOOST_CHECK_EQUAL(progress.content.uniqueObjects.value(), 0);
        confirm(f, 10);
        f.publish();
        auto done = composition(f);
        BOOST_CHECK_EQUAL(done.live.logicalBytes.value(), 10);
        BOOST_CHECK_EQUAL(done.content.envelopeBytes.value(), encrypted ? 216 : 0);
        BOOST_CHECK_EQUAL(done.content.indexBytes.value(), encrypted ? 24 : 0);
        BOOST_CHECK_EQUAL(done.ledger.retained.value(), encrypted ? 250 : 10);
        BOOST_CHECK_EQUAL(done.uploads.active.value(), 0);
        Pipeline multi(encrypted, 32769);
        confirm(multi, 32769);
        multi.publish();
        auto block = composition(multi);
        BOOST_CHECK_EQUAL(block.content.envelopeBytes.value(), encrypted ? 256 : 0);
        BOOST_CHECK_EQUAL(block.content.indexBytes.value(), encrypted ? 48 : 0);
        BOOST_CHECK_EQUAL(block.ledger.retained.value(), encrypted ? 33073 : 32769);
    }
}
/// 从真实发布对象创建成员分享。目标为另一账户的个人根目录。
struct SharedSource : Pipeline {
    NodeId folder = u.target.parentId;
    NodeId copy = bootstrapId<NodeId>(11);
    NodeId emptyCopy = bootstrapId<NodeId>(12);
    NodeId nestedCopy = bootstrapId<NodeId>(13);
    NodeId fileCopy = bootstrapId<NodeId>(14);
    ShareId share;
    explicit SharedSource(bool encrypted)
        : Pipeline(encrypted, 65543, {}, Source::Member), share(createLink()) {}

    ShareId createLink() {
        confirm(patch(desc.length.value()));
        publish();
        auto store = take(system::makeLinuxShareKeyStore());
        auto key = take(store->load(*owner->lease, seed.identity.instanceId));
        auto issued = take(key->issue());
        ShareInfo info{ issued.id, u.userId, bootstrapId<OperationId>(15), folder, "folder", NodeKind::Directory,
                        now, now + std::chrono::hours(24), false };
        auto tx = take(db->beginDriveWrite());
        BOOST_REQUIRE(dynamic_cast<ShareRepository&>(*tx).createShare(
            info, { issued.digest, std::move(issued.sealed), {} }, {}, seed.requestId));
        BOOST_REQUIRE(tx->commit());
        return info.id;
    }

    /// 每笔保存都从当前事务重新取得范围、账户、目标及源树版本。
    DirectoryCopyPlan plan(DriveTransaction& tx) {
        auto& shares = dynamic_cast<ShareReader&>(tx);
        auto row = take(shares.findShare(share));
        BOOST_REQUIRE(row && row->owner == u.userId);
        BOOST_REQUIRE(take(tx.users().find(row->owner)).value().enabled);
        BOOST_REQUIRE(take(tx.users().find(seed.adminUserId)).value().enabled);
        auto source = take(shares.resolve(share, folder, now));
        auto space = take(tx.spaces().findPrivate(seed.adminUserId)).value();
        auto path = take(tx.nodes().findActiveDirectoryPath(space.id, space.rootNodeId));
        BOOST_REQUIRE_EQUAL(path.size(), 1U);
        QueryBudget budget;
        budget.activeTreeLimit = 3;
        auto tree = take(tx.tree().activeSubtree(folder, budget));
        auto current = take(tx.nodes().find(folder)).value();
        return { std::move(tree), { folder, current.metadata.revision }, space.id, { space.rootNodeId, path.back().revision }, source.name, seed.adminUserId, now, { { folder, copy }, { bootstrapId<NodeId>(9), emptyCopy }, { node, nestedCopy } } };
    }

    Result<NodeDetails> save(DriveTransaction& tx) {
        auto p = plan(tx);
        auto total = take(validateDirectoryCopyPlan(p)).total;
        BOOST_REQUIRE(tx.quotas().chargeUsed(SpaceQuota{ p.destinationSpace }, total));
        BOOST_REQUIRE(tx.nodeAccounting().chargeUsed(total.nodes));
        return dynamic_cast<DirectoryCopyRepository&>(tx).copyDirectory(p, seed.requestId);
    }

    /// 独立连接同时检查名额、对象引用和复制审计，不能只按目标名称认定成功。
    void verifyCopies(int directories, int singleFiles) {
        reopen();
        auto read = take(db->beginDriveRead());
        auto usage = take(read->quotas().get(SpaceQuota{ seed.privateSpaceId })).state.used;
        BOOST_CHECK_EQUAL(usage.nodes.value(), 1 + directories * 3 + singleFiles);
        BOOST_CHECK_EQUAL(usage.bytes.value(), (directories + singleFiles) * desc.length.value());
        BOOST_CHECK_EQUAL(take(read->nodeAccounting().get()).used.value(), 6 + directories * 3 + singleFiles);
        BOOST_CHECK_EQUAL(take(read->nodes().find(seed.privateRootId)).value().metadata.revision.value(), 1 + directories + singleFiles);
        BOOST_CHECK(take(read->storage().get()).retained == charge.retained);
        BOOST_CHECK(!take(read->storage().get()).reserved.value());
        auto info = take(dynamic_cast<ShareReader&>(*read).findShare(share)).value();
        BOOST_CHECK(!info.downloadCount.value() && !info.accessCount.value());
        auto connection = take(openSqliteDatabase(root / ".anof/metadata.sqlite3"));
        auto scalar = [&](const std::string& sql) {
            auto statement = take(SqliteStatement::prepare(*connection, sql));
            BOOST_REQUIRE(take(statement->step()));
            return take(statement->integer(0));
        };
        BOOST_CHECK_EQUAL(scalar("SELECT count(*) FROM shares"), 1);
        BOOST_CHECK_EQUAL(scalar("SELECT count(*) FROM nodes WHERE blob_id='" + blob.toString() + "'"), 1 + directories + singleFiles);
        BOOST_CHECK_EQUAL(scalar("SELECT count(*) FROM drive_audit_events"), directories + singleFiles);
        auto events = "SELECT count(*) FROM drive_audit_events WHERE actor_id='" + seed.adminUserId.toString() +
                      "' AND request_id='" + seed.requestId.toString() + "' AND ";
        BOOST_CHECK_EQUAL(scalar(events + "kind=8 AND first_id='" + folder.toString() + "' AND second_id='" + copy.toString() + "'"), directories);
        BOOST_CHECK_EQUAL(scalar(events + "kind=2 AND first_id='" + node.toString() + "' AND second_id='" + fileCopy.toString() + "'"), singleFiles);
    }
};

// 审计拒绝时全部回滚。丢失提交回执后，独立连接应只看到一次完整目录复制。
BOOST_AUTO_TEST_CASE(private_share_copy_atomicity_and_unknown_commit) {
    SharedSource f(true);
    for (bool lost : { false, true }) {
        auto connection = take(openSqliteDatabase(f.root / ".anof/metadata.sqlite3"));
        if (lost) {
            sqlite3_wal_hook(connection->handle(), [](void*, sqlite3*, const char*, int) { return SQLITE_IOERR; }, nullptr);
        } else {
            BOOST_REQUIRE(connection->execute(
                "CREATE TEMP TRIGGER reject_copy BEFORE INSERT ON main.drive_audit_events "
                "BEGIN SELECT raise(ABORT,'audit'); END"));
        }
        bool active = false;
        SqliteMetadataTransaction tx(*connection, active, bootstrapBudget);
        BOOST_REQUIRE(tx.begin());
        auto result = f.save(tx);
        BOOST_REQUIRE_EQUAL(bool(result), lost);
        auto committed = tx.commit();
        BOOST_REQUIRE(!committed);
        if (lost) BOOST_CHECK(committed.error().code == ErrorCode::CommitOutcomeUnknown);
        f.verifyCopies(lost ? 1 : 0, 0);
    }
    auto tx = take(f.db->beginDriveWrite());
    auto duplicate = f.save(*tx);
    BOOST_REQUIRE(!duplicate);
    BOOST_CHECK(duplicate.error().code == ErrorCode::NameConflict);
    BOOST_CHECK(!tx->commit());
    tx.reset();
    f.verifyCopies(1, 0);
}

// 预检不保留额度。另一连接收紧上限后，当前项即使先写入节点和审计也必须整体回滚。
BOOST_AUTO_TEST_CASE(private_share_copy_rechecks_destination_quota) {
    SharedSource f(false);
    auto scope = SpaceQuota{ f.seed.privateSpaceId };
    auto before = take(f.db->beginDriveRead());
    auto quota = take(before->quotas().get(scope));
    auto tree = take(before->tree().activeSubtree(f.folder, {}));
    auto total = take(summarizeTree(tree)).total;
    BOOST_REQUIRE(chargeUsed(quota.state, total));
    auto other = take(openSqliteContentStore(*f.owner->lease, *f.owner->protection, { bootstrapBudget, {} }));
    auto change = take(other->beginDriveWrite());
    take(change->quotas().setLimit(scope, quota.revision, quota.state.used));
    BOOST_REQUIRE(change->commit());
    BOOST_CHECK(take(before->quotas().get(scope)).revision == quota.revision);
    before.reset();

    auto tx = take(f.db->beginDriveWrite());
    auto plan = f.plan(*tx);
    BOOST_REQUIRE(dynamic_cast<DirectoryCopyRepository&>(*tx).copyDirectory(plan, f.seed.requestId));
    auto current = take(validateDirectoryCopyPlan(plan)).total;
    BOOST_REQUIRE(tx->nodeAccounting().chargeUsed(current.nodes));
    auto charged = tx->quotas().chargeUsed(scope, current);
    BOOST_REQUIRE(!charged);
    BOOST_CHECK(charged.error().code == ErrorCode::QuotaExceeded);
    BOOST_CHECK(!tx->commit());
    tx.reset();
    f.verifyCopies(0, 0);
}
// 预检快照仍能读到旧状态，后续写事务必须看到另一连接提交的改名与撤销。
BOOST_AUTO_TEST_CASE(private_share_snapshot_does_not_authorize_after_revocation) {
    SharedSource f(false);
    auto old = take(f.db->beginDriveRead());
    auto& before = dynamic_cast<ShareReader&>(*old);
    BOOST_REQUIRE(before.resolve(f.share, f.node, f.now));
    auto other = take(openSqliteContentStore(*f.owner->lease, *f.owner->protection, { bootstrapBudget, {} }));
    auto change = take(other->beginDriveWrite());
    take(change->users().setDisplayName(f.u.userId, {}, take(DisplayName::parse("Changed")), f.now));
    BOOST_REQUIRE(take(dynamic_cast<ShareRepository&>(*change).revokeShare(f.u.userId, f.share, f.seed.requestId, f.now)));
    BOOST_REQUIRE(change->commit());
    BOOST_CHECK_EQUAL(take(old->users().find(f.u.userId)).value().displayName.value(), "Owner");
    BOOST_REQUIRE(before.resolve(f.share, f.node, f.now));
    old.reset();
    auto tx = take(f.db->beginDriveWrite());
    BOOST_CHECK_EQUAL(take(tx->users().find(f.u.userId)).value().displayName.value(), "Changed");
    auto result = dynamic_cast<ShareReader&>(*tx).resolve(f.share, f.node, f.now);
    BOOST_REQUIRE(!result);
    BOOST_CHECK(result.error().code == ErrorCode::NotFound);
    tx.reset();
    f.verifyCopies(0, 0);
}
// 分项复制后清除源账户，两个副本仍须能独立定位同一份原文和版本索引。
BOOST_AUTO_TEST_CASE(private_share_copies_survive_source_deletion_and_gc_scan) {
    for (bool encrypted : { false, true }) {
        SharedSource f(encrypted);
        {
            auto tx = take(f.db->beginDriveWrite());
            BOOST_REQUIRE(f.save(*tx));
            BOOST_REQUIRE(tx->commit());
        }
        {
            auto tx = take(f.db->beginDriveWrite());
            auto source = take(dynamic_cast<ShareReader&>(*tx).resolve(f.share, f.node, f.now));
            auto object = take(tx->blobs().findByNode(source.id)).value();
            auto space = take(tx->spaces().findPrivate(f.seed.adminUserId)).value();
            auto parent = take(tx->nodes().find(space.rootNodeId)).value().metadata;
            BOOST_REQUIRE(tx->quotas().chargeUsed(SpaceQuota{ space.id }, f.quota));
            BOOST_REQUIRE(tx->nodeAccounting().chargeUsed(f.quota.nodes));
            BOOST_REQUIRE(tx->nodes().insertFile({ { f.fileCopy, space.id, parent.id, source.name, f.seed.adminUserId, f.now },
                                                   object.id }));
            BOOST_REQUIRE(tx->nodes().advanceRevision(parent.id, parent.revision, f.now));
            BOOST_REQUIRE(tx->driveAudit().append({ f.seed.requestId, f.now, f.seed.adminUserId,
                                                    FileCopied{ source.id, f.fileCopy } }));
            BOOST_REQUIRE(tx->commit());
        }
        f.verifyCopies(1, 1);
        {
            auto tx = take(f.db->beginDeletionWrite());
            auto& tasks = tx->deletions();
            auto user = f.u.userId;
            auto task = take(tasks.accept({ user, {}, f.seed.adminUserId, f.seed.requestId, f.now }));
            task = take(tasks.finishTransfers({ user, task.revision }, f.now));
            task = take(tasks.purgePrivateBatch({ user, task.revision }, f.now));
            take(tasks.finalize({ user, task.revision }, f.now));
            BOOST_REQUIRE(tx->commit());
        }
        f.reopen();
        auto read = take(f.db->beginDriveRead());
        BOOST_CHECK(!take(read->nodes().find(f.node)));
        BOOST_CHECK(!take(read->spaces().findPrivate(f.u.userId)));
        auto share = take(dynamic_cast<ShareReader&>(*read).findShare(f.share)).value();
        BOOST_CHECK(share.state(f.now) == ShareState::Revoked);
        auto tree = take(read->tree().activeSubtree(f.copy, {}));
        BOOST_REQUIRE_EQUAL(tree.members.size(), 3U);
        for (auto id : { f.copy, f.emptyCopy, f.nestedCopy, f.fileCopy }) {
            auto node = take(read->nodes().find(id)).value().metadata;
            BOOST_CHECK(node.createdBy == f.seed.adminUserId && node.spaceId == f.seed.privateSpaceId);
            BOOST_CHECK(node.parentId == (id == f.copy || id == f.fileCopy ? f.seed.privateRootId : f.copy));
            BOOST_CHECK_EQUAL(node.name, id == f.copy ? "folder" : id == f.emptyCopy ? "empty"
                                                                                     : "test");
        }
        auto later = f.now + std::chrono::hours(48);
        BOOST_CHECK(take(read->blobLifecycle().gcCandidates(later, take(PageSize::from(16)), {})).items.empty());
        BOOST_CHECK(!take(read->blobLifecycle().record(f.blob)).value().unreferencedAt);
        BOOST_CHECK(take(read->storage().get()).retained == f.charge.retained);
        for (auto id : { f.nestedCopy, f.fileCopy }) {
            auto object = take(read->blobs().findByNode(id)).value();
            BOOST_REQUIRE(object.id == f.blob && object.contentId == f.desc.id);
        }
        read.reset();
        {
            auto tx = take(f.db->beginDriveWrite());
            BOOST_CHECK(!tx->blobs().markUnreferenced(f.blob, {}, later));
            BOOST_CHECK(!tx->commit());
        }
        auto index = take(openSqliteContentIndex(*f.owner->lease, *f.owner->protection));
        auto point = take(index->checkpoint(ObjectFile{ f.blob }));
        auto handle = take(f.files->openContent(ObjectFile{ f.blob }, point, ContentAccess::Read, f.empty));
        f.read(*handle, point);
    }
}
// 在线连接遇到版本标记矛盾时拒绝打开并保留原值。
BOOST_AUTO_TEST_CASE(online_connections_reject_inconsistent_schema_markers_without_repair) {
    Fixture f;
    auto& lease = *f.owner->lease;
    auto& keys = *f.owner->protection;
    auto db = take(SqliteConnection::open(f.root / ".anof/metadata.sqlite3", {}, SqliteOpenMode::Inspect));
    for (auto version : { kContentSchemaVersion - 1, kContentSchemaVersion + 1 }) {
        for (bool pragma : { true, false }) {
            auto setter = [=](std::int64_t value) {
                return (pragma ? "PRAGMA user_version=" : "UPDATE schema_info SET version=") + std::to_string(value);
            };
            BOOST_REQUIRE(db->execute(setter(version)));
            BOOST_CHECK(!openSqliteContentIndex(lease, keys));
            BOOST_CHECK(!openSqliteAuditRetention(lease, keys));
            auto q = take(SqliteStatement::prepare(*db, pragma ? "PRAGMA user_version" : "SELECT version FROM schema_info"));
            BOOST_REQUIRE(take(q->step()));
            BOOST_CHECK_EQUAL(take(q->integer(0)), version);
            q.reset();
            BOOST_REQUIRE(db->execute(setter(kContentSchemaVersion)));
        }
    }
}
// 在同一持锁实例中验证发布、范围读取与原文摘要。
BOOST_AUTO_TEST_CASE(content_transfer_uses_single_instance_for_publication_range_and_hash) {
    for (bool encrypted : { false, true }) {
        Pipeline f(encrypted, 32769);
        auto& lease = *f.owner->lease;
        auto& keys = *f.owner->protection;
        auto factory = take(storage::makeLocalContentFileFactory());
        ContentTransfer transfer(take(factory->open(lease, keys)), take(openSqliteContentIndex(lease, keys)),
                                 take(storage::openLocalTransferUtilities(lease, keys)));
        f.confirm(f.patch(32769));
        f.beginPublication();
        BOOST_REQUIRE(!transfer.publish(f.id, f.blob).index());
        BOOST_REQUIRE(!transfer.syncPublication(f.id, f.blob).index());
        auto file = std::get<OwnedTransferFile>(transfer.open(ObjectFile{ f.blob }, false));
        auto stat = std::get<TransferFileStat>(transfer.stat(*file));
        BOOST_CHECK_EQUAL(stat.size.value(), 32769);
        BOOST_CHECK(stat.evidence.size == f.charge.file);
        TransferBlock output;
        BOOST_REQUIRE(!transfer.read(*file, offset(32767), 2, output).index());
        BOOST_REQUIRE_EQUAL(output.size, 2);
        auto hash = std::get<OwnedTransferHash>(transfer.beginHash());
        BOOST_REQUIRE(!transfer.updateHash(*hash, output).index());
        BOOST_CHECK(std::get<Sha256>(transfer.finishHash(std::move(hash))) == digest(f.data.substr(32767)));
        BOOST_CHECK(!transfer.capacity().index());
        auto marker = f.root / ".anof/instance.json";
        fs::rename(marker, f.root / ".anof/missing");
        BOOST_CHECK(storage::openLocalTransferFileStore(f.root).index());
        BOOST_CHECK(!openSqliteContentIndex(lease, keys));
        BOOST_CHECK(!openSqliteAuditRetention(lease, keys));
        BOOST_CHECK(!storage::openLocalTransferUtilities(lease, keys));
    }
}
// 磁盘索引能看到后续已提交日志，两次查询之间不占旧快照。
BOOST_AUTO_TEST_CASE(disk_index_tracks_committed_wal_without_holding_a_snapshot) {
    for (bool encrypted : { false, true }) {
        Pipeline f(encrypted, 41);
        auto index = take(openSqliteContentIndex(*f.owner->lease, *f.owner->protection));
        TemporaryFile key{ f.id };
        BOOST_CHECK(!index->checkpoint(ObjectFile{ f.blob }));
        BOOST_CHECK(!index->checkpoint(TemporaryFile{ bootstrapId<UploadId>(11) }));
        BOOST_CHECK_EQUAL(take(index->checkpoint(key)).confirmed.value(), 0);
        auto change = f.patch(17);
        auto tx = take(f.db->beginDriveWrite());
        BOOST_REQUIRE(dynamic_cast<ContentRepository&>(*tx).confirmPatch(f.id, change));
        BOOST_CHECK_EQUAL(take(index->checkpoint(key)).confirmed.value(), 0);
        auto next = f.u;
        next.durableOffset = change.end;
        f.replace(*tx, next);
        tx.reset();
        BOOST_CHECK_EQUAL(take(index->checkpoint(key)).confirmed.value(), 17);
        BOOST_CHECK(!index->versions(f.desc.id, { 0, 2 }));
        BOOST_CHECK(take(index->versions(f.desc.id, { 0, encrypted ? 1u : 0u })).versions == change.changed.versions);
        bool refused = false;
        std::thread other([&] { refused = !index->checkpoint(key); });
        other.join();
        BOOST_CHECK(refused);
        auto db = take(SqliteConnection::open(f.root / ".anof/metadata.sqlite3", {}, SqliteOpenMode::Inspect));
        auto checkpoint = take(SqliteStatement::prepare(*db, "PRAGMA wal_checkpoint(TRUNCATE)"));
        BOOST_REQUIRE(take(checkpoint->step()));
        BOOST_CHECK_EQUAL(take(checkpoint->integer(0)), 0);
        checkpoint.reset();
        std::unique_ptr<ContentFile> handle;
        auto receipt = f.commitPatch(41, handle);
        take(dynamic_cast<ContentAppendFile&>(*handle).finishCommittedPatch(receipt));
        handle.reset();
        auto blob = f.publish();
        BOOST_CHECK(!index->checkpoint(key));
        BOOST_CHECK(take(index->checkpoint(ObjectFile{ f.blob })).seal == blob.sha256);
        BOOST_CHECK(take(index->versions(f.desc.id, { 0, encrypted ? 1u : 0u })).id == f.desc.id);
    }
}
// 候选对象改名、发布冲突和取消后仍应按真实归属定位内容。
BOOST_AUTO_TEST_CASE(disk_index_resolves_pending_rename_conflict_and_cancelled_object) {
    for (bool encrypted : { false, true }) {
        Pipeline f(encrypted, 41);
        f.confirm(f.patch(41));
        f.beginPublication();
        auto index = take(openSqliteContentIndex(*f.owner->lease, *f.owner->protection));
        auto point = take(index->checkpoint(TemporaryFile{ f.id }));
        ObjectFile object{ f.blob };
        BOOST_REQUIRE(take(index->checkpoint(object)).content.id == f.desc.id);
        take(f.files->publishContent(f.id, f.blob, point));
        take(f.files->syncPublishedContent(f.id, f.blob, take(index->checkpoint(TemporaryFile{ f.id }))));
        BOOST_CHECK(take(index->checkpoint(object)).seal == point.seal);
        auto next = f.u;
        next.state = UploadState::Ready;
        next.location = StagingLocation::Object;
        next.lastError = TransferFailure::NameConflict;
        f.replace(*take(f.db->beginDriveWrite()), next);
        BOOST_CHECK(take(index->checkpoint(object)).seal == point.seal);
        BOOST_CHECK(!index->checkpoint(TemporaryFile{ f.id }));
        next = f.u;
        next.state = UploadState::Cancelled;
        next.cleanupPending = true;
        next.terminalAt = f.now;
        next.forgetAfter = f.now + std::chrono::hours(24);
        auto tx = take(f.db->beginDriveWrite());
        BOOST_REQUIRE(tx->quotas().releaseReservation(f.scope, f.quota));
        BOOST_REQUIRE(tx->nodeAccounting().releaseReservation(f.quota.nodes));
        f.replace(*tx, next);
        tx.reset();
        auto pending = take(index->checkpoint(object));
        BOOST_CHECK(pending.content.id == f.desc.id && pending.seal == point.seal);
        BOOST_CHECK(take(index->versions(f.desc.id, { 0, encrypted ? 1u : 0u })).id == f.desc.id);
        take(f.files->removeContent(object, pending.content));
        tx = take(f.db->beginDriveWrite());
        BOOST_REQUIRE(dynamic_cast<ContentRepository&>(*tx).releaseContent(f.id, f.u.generation));
        BOOST_REQUIRE(tx->storage().releaseReservation(f.charge.reservation));
        next = f.u;
        next.cleanupPending = false;
        f.replace(*tx, next);
        BOOST_CHECK(!index->checkpoint(object));
        BOOST_CHECK(!index->versions(f.desc.id, { 0, 0 }));
    }
}
// 同一候选对象存在两个活动归属时禁止猜测正确版本。
BOOST_AUTO_TEST_CASE(disk_index_rejects_two_live_owners_for_one_pending_key) {
    Pipeline f(true, 41);
    f.confirm(f.patch(41));
    f.beginPublication();
    auto index = take(openSqliteContentIndex(*f.owner->lease, *f.owner->protection));
    auto db = take(SqliteConnection::open(f.root / ".anof/metadata.sqlite3", {}, SqliteOpenMode::Inspect));
    auto id = bootstrapId<UploadId>(10).toString();
    auto content = bootstrapId<ContentId>(11).toString();
    BOOST_REQUIRE(db->beginWrite());
    BOOST_REQUIRE(db->execute("INSERT INTO uploads SELECT '" + id + "',user_id,'" + id + "',space_id,original_parent_id,original_name,"
                                                                                         "length,expected_sha256,parent_id,name,durable_offset,state,generation,actual_sha256,pending_blob_id,"
                                                                                         "staging_location,result_node_id,created_at,last_progress_at,expires_at,terminal_at,last_error,"
                                                                                         "cancel_requested,cleanup_pending,result_deleted_at,idle_days,absolute_deadline,forget_after FROM uploads"));
    BOOST_REQUIRE(db->execute("INSERT INTO contents SELECT '" + content + "',format,length,confirmed,slot,seal,'" + id +
                              "',NULL,reserved FROM contents"));
    BOOST_REQUIRE(db->execute("INSERT INTO content_versions SELECT '" + content + "',page,versions FROM content_versions"));
    BOOST_REQUIRE(db->commit());
    BOOST_CHECK(!index->checkpoint(ObjectFile{ f.blob }));
    BOOST_CHECK(!index->checkpoint(TemporaryFile{ f.id }));
    BOOST_CHECK(!index->versions(f.desc.id, { 0, 1 }));
}
// 容量、摘要和审计清理只能使用与租约绑定的实例。
BOOST_AUTO_TEST_CASE(bound_utilities_and_retention_use_only_the_locked_instance) {
    for (bool encrypted : { false, true }) {
        Fixture f(encrypted);
        auto& lease = *f.owner->lease;
        auto& keys = *f.owner->protection;
        auto util = take(storage::openLocalTransferUtilities(lease, keys));
        BOOST_CHECK(!dynamic_cast<TransferFileStore*>(util.get()));
        BOOST_CHECK(storage::openLocalTransferFileStore(f.root).index());
        auto capacity = std::get<DiskCapacity>(util->capacity());
        struct statvfs sample {};
        BOOST_REQUIRE_EQUAL(::statvfs((f.root / ".anof/uploads").c_str(), &sample), 0);
        BOOST_CHECK_EQUAL(capacity.volume.value(), static_cast<std::int64_t>(sample.f_blocks * sample.f_frsize));
        BOOST_CHECK(capacity.free.value() > 0 && capacity.free.value() <= capacity.volume.value());
        auto hash = std::get<OwnedTransferHash>(util->beginHash());
        TransferBlock block;
        block.size = block.bytes.size();
        block.bytes.fill('x');
        BOOST_REQUIRE(!util->updateHash(*hash, block).index());
        block.size = 3;
        BOOST_REQUIRE(!util->updateHash(*hash, block).index());
        BOOST_CHECK(std::get<Sha256>(util->finishHash(std::move(hash))) == digest(std::string(block.bytes.size() + 3, 'x')));
        BOOST_CHECK(std::get<Sha256>(util->finishHash(std::get<OwnedTransferHash>(util->beginHash()))) == digest(""));
        auto audit = take(openSqliteAuditRetention(lease, keys));
        auto db = take(SqliteConnection::open(f.root / ".anof/metadata.sqlite3", {}, SqliteOpenMode::Inspect));
        BOOST_REQUIRE(db->execute(
            "INSERT INTO maintenance_runs SELECT instance_id,bootstrap_operation_id,instance_id,"
            "lower(hex(zeroblob(32))),1,1,1,1 FROM instance_settings"));
        auto now = f.seed.createdAt + std::chrono::hours(24 * 91);
        auto limit = AuditBatchSize::from(100).value();
        BOOST_CHECK_GT(take(audit->eraseExpired({ now, limit })).removed.value(), 0);
        BOOST_CHECK_EQUAL(take(audit->eraseCompletedRuns(now, limit)).removed.value(), 1);
        auto q = take(SqliteStatement::prepare(
            *db, "SELECT (SELECT count(*) FROM maintenance_runs) + (SELECT count(*) FROM identity_audit_events)"));
        BOOST_REQUIRE(take(q->step()));
        BOOST_CHECK_EQUAL(take(q->integer(0)), 0);
        ContentConfiguration other{ ContentFormat::XChaCha20Poly1305V1, f.key("wrong") };
        auto wrong = take(f.keys->load(other, { f.root }, {}));
        BOOST_CHECK(!openSqliteContentIndex(lease, *wrong));
        BOOST_CHECK(!openSqliteAuditRetention(lease, *wrong));
        BOOST_CHECK(!storage::openLocalTransferUtilities(lease, *wrong));
    }
}
// 尾块改写回滚后旧前缀可恢复，发布后的多个引用共用同份内容。
BOOST_AUTO_TEST_CASE(rollback_tail_rewrite_publication_and_shared_references) {
    for (bool encrypted : { false, true }) {
        Pipeline f(encrypted, 41);
        f.confirm(f.patch(17));
        f.recover();
        auto aborted = f.patch(40);
        f.confirm(aborted, true);
        f.recover();
        BOOST_CHECK_EQUAL(f.point().confirmed.value(), 17);
        auto committed = f.patch(40);
        if (encrypted) BOOST_CHECK(aborted.changed.versions != committed.changed.versions);
        f.confirm(committed);
        f.recover();
        f.confirm(f.patch(41));
        f.recover();
        auto blob = f.publish();
        auto tx = take(f.db->beginDriveWrite());
        BOOST_REQUIRE(tx->quotas().chargeUsed(f.scope, f.quota));
        BOOST_REQUIRE(tx->nodeAccounting().chargeUsed(f.quota.nodes));
        BOOST_REQUIRE(tx->nodes().insertFile(
            { { bootstrapId<NodeId>(11), f.seed.privateSpaceId, f.seed.privateRootId, "copy", f.u.userId, f.now },
              f.blob }));
        BOOST_REQUIRE(tx->commit());
        f.reopen();
        auto p = f.point();
        auto file = take(f.files->openContent(ObjectFile{ f.blob }, p, ContentAccess::Read, f.empty));
        f.read(*file, p, 3, 29);
        BOOST_CHECK(take(take(f.db->beginDriveRead())->storage().get()).retained == f.charge.retained);
        auto stored = readFile(f.root / ".anof" / blob.storageKey());
        BOOST_CHECK_EQUAL(stored.size(), f.charge.file.value());
        BOOST_CHECK((stored.find(f.data) == std::string::npos) == encrypted);
    }
}
// 版本跨页时仍可分窗读取，跨块认证失败不得交付部分明文。
BOOST_AUTO_TEST_CASE(packed_version_pages_and_cross_block_failure) {
    Pipeline f(true, 129 * kContentBlockBytes + 7);
    f.confirm(f.patch(f.desc.length.value()));
    auto p = f.point();
    BOOST_CHECK_EQUAL(f.window({ 127, 3 }).versions.size(), 3);
    auto file = take(f.files->openContent(TemporaryFile{ f.id }, p, ContentAccess::Read, f.empty));
    f.read(*file, p, 127 * kContentBlockBytes - 1, 128 * kContentBlockBytes + 6);
    auto start = offset(kContentBlockBytes - 1);
    auto versions = f.window({ 0, 2 });
    versions.versions.back().front() ^= 1;
    TransferBlock out;
    out.bytes.fill(1);
    BOOST_CHECK(std::holds_alternative<ContentError>(file->read(start, 3, versions, out)));
    BOOST_CHECK(!out.size && std::all_of(out.bytes.begin(), out.bytes.end(), [](auto x) { return x == 0; }));
    BOOST_CHECK(!dynamic_cast<ContentReader&>(*take(f.db->beginTransferRead())).versions(f.desc.id, { 1, 0 }));
    BOOST_CHECK(!dynamic_cast<ContentReader&>(*take(f.db->beginTransferRead())).versions(f.desc.id, { 0, 258 }));
}

/// 复用同一上传现场验证捕获、修复与恢复。
struct Offline : Pipeline {
    std::atomic<bool> cancelled{ false };
    MaintenanceContext call{ bootstrapId<OperationId>(12), cancelled };
    ContentProtection& keys = *owner->protection;
    InstanceLease& lease = *owner->lease;
    std::unique_ptr<OfflineInstanceAccess> access = take(system::makeLinuxOfflineInstanceAccess(keys));
    std::unique_ptr<MaintenanceFileStore> disk = take(storage::makeLocalMaintenanceFileStore(keys));
    ContentMaintenance& content = dynamic_cast<ContentMaintenance&>(*disk);
    std::unique_ptr<MetadataSnapshot> snapshot = take(makeSqliteMetadataSnapshot(keys, bootstrapBudget));
    Directory work{ "/tmp" };
    using Pipeline::Pipeline;
};
// 捕获、规范化及恢复应沿用内容绑定并独立生成邀请密钥。
BOOST_AUTO_TEST_CASE(capture_copy_normalize_and_restore_independent_keys) {
    for (bool encrypted : { false, true }) {
        Offline f(encrypted, 41);
        f.confirm(f.patch(41));
        auto b = f.publish();
        auto p = f.point();
        auto tx = take(f.db->beginDriveWrite());
        BOOST_REQUIRE(tx->quotas().chargeUsed(f.scope, f.quota));
        BOOST_REQUIRE(tx->nodeAccounting().chargeUsed(f.quota.nodes));
        BOOST_REQUIRE(tx->nodes().insertFile(
            { { bootstrapId<NodeId>(11), f.seed.privateSpaceId, f.seed.privateRootId, "copy", f.u.userId, f.now },
              f.blob }));
        BOOST_REQUIRE(tx->commit());
        tx.reset();
        f.db.reset();
        auto& c = f.call;
        auto capture = maintained(f.access->captureInspection(c, f.lease, f.work.path));
        auto inspection = take(makeSqliteMetadataInspection(f.keys));
        auto reader = maintained(inspection->open(c, *capture));
        auto identity = maintained(reader->identity(c));
        BOOST_CHECK(identity.content == f.keys.binding() && identity.schemaVersion == kContentSchemaVersion &&
                    identity.formatVersion == kContentInstanceFormat);
        BOOST_CHECK(maintained(reader->summary(c)).complete);
        auto observed = maintained(f.content.inspectContent(c, f.lease, ObjectFile{ f.blob }, p, InspectionMode::Full));
        auto path = f.work.path / "backup";
        auto dest = maintained(f.access->acquireDestination(c, f.root, path));
        BOOST_REQUIRE(f.snapshot->exportConsistent(c, f.lease, *dest));
        auto exclusions = maintained(f.snapshot->normalizeBackup(c, *dest));
        BOOST_CHECK_EQUAL(exclusions.uploads.value(), 1);
        auto database = maintained(f.snapshot->verifyBackup(c, *dest));
        auto entry = maintained(f.content.copyContent(c, f.lease, *dest, b, p, observed.main));
        BOOST_CHECK(entry.stored.size == f.charge.file);
        BOOST_REQUIRE(f.content.appendContentIndex(c, *dest, { entry }));
        BOOST_CHECK(!f.content.appendContentIndex(c, *dest, { entry }));
        auto index = maintained(f.disk->finishObjectIndex(c, *dest));
        auto config = maintained(f.disk->writeConfiguration(c, *dest, f.cfg));
        BackupManifest manifest{ kContentBackupFormat,
                                 "sqlite",
                                 "test",
                                 kContentSchemaVersion,
                                 kContentInstanceFormat,
                                 bootstrapId<BackupId>(14),
                                 f.seed.identity.instanceId,
                                 f.now,
                                 database,
                                 config,
                                 index,
                                 exclusions,
                                 f.keys.binding(),
                                 f.charge.file,
                                 f.charge.index };
        BOOST_REQUIRE(validateContentManifest(manifest));
        auto wrong = manifest;
        wrong.physicalBytes = ByteCount{};
        BOOST_CHECK(!validateContentManifest(wrong));
        BOOST_REQUIRE(f.disk->sealBackup(c, *dest, manifest));
        BOOST_REQUIRE(f.disk->publish(c, *dest));
        BOOST_CHECK(!fs::exists(path / "invite.key"));
        if (encrypted) {
            const auto secret = readFile(f.cfg.content.keyFile);
            for (auto& item : fs::recursive_directory_iterator(path)) {
                if (!item.is_regular_file()) continue;
                auto bytes = readFile(item.path());
                BOOST_CHECK(bytes.find(secret) == std::string::npos && bytes.find(f.data) == std::string::npos);
            }
        }
        auto backup = maintained(f.disk->openBackup(c, path));
        auto page = maintained(f.content.contentPage(c, *backup, PageSize::from(1).value(), {}));
        BOOST_REQUIRE_EQUAL(page.items.size(), 1);
        BOOST_CHECK(page.items.front().blob.contentId == b.contentId && page.items.front().stored.sha256 == entry.stored.sha256);
        MaintenanceContext cancelledRestore{ bootstrapId<OperationId>(15), f.cancelled };
        auto interruptedSource = maintained(f.disk->openBackup(cancelledRestore, path));
        auto interrupted = maintained(f.access->acquireDestination(cancelledRestore, f.root, f.work.path / "interrupted"));
        BOOST_REQUIRE(f.disk->copyBackup(cancelledRestore, *interruptedSource, *interrupted));
        f.cancelled = true;
        BOOST_CHECK(!f.snapshot->prepareRestore(cancelledRestore, *interrupted, manifest.instance));
        f.cancelled = false;
        BOOST_CHECK(!fs::exists(interrupted->target()) && !fs::exists(interrupted->staging() / "invite.key"));
        BOOST_CHECK(fs::exists(interrupted->staging() / "metadata.sqlite3"));
        auto restored = f.work.path / "restored";
        auto stage = maintained(f.access->acquireDestination(c, f.root, restored));
        BOOST_REQUIRE(f.disk->copyBackup(c, *backup, *stage));
        if (encrypted) {
            auto wrongCfg = f.cfg;
            wrongCfg.content.keyFile = f.key("wrong");
            BOOST_CHECK(!f.disk->writeConfiguration(c, *stage, wrongCfg));
        }
        BOOST_REQUIRE(f.disk->writeConfiguration(c, *stage, f.cfg));
        BOOST_REQUIRE(f.snapshot->prepareRestore(c, *stage, manifest.instance));
        BOOST_REQUIRE(f.disk->sealRestoredInstance(c, *stage, manifest.instance));
        BOOST_REQUIRE(f.disk->publish(c, *stage));
        BOOST_CHECK(readFile(restored / ".anof/invite.key") != readFile(f.root / ".anof/invite.key"));
        auto lock = take(take(system::makeLinuxInstanceLockProvider())->acquire(restored));
        auto owner = take(protectInstance(std::move(lock), f.cfg, *f.bindings, *f.Fixture::keys));
        auto target = take(openSqliteContentStore(*owner.lease, *owner.protection, { bootstrapBudget, {} }));
        auto read = take(target->beginDriveRead());
        BOOST_CHECK(!take(read->uploads().find(f.id)));
        BOOST_CHECK(take(dynamic_cast<ContentReader&>(*read).checkpoint(f.blob)).seal == p.seal);
        BOOST_CHECK(take(read->storage().get()).retained == f.charge.retained);
        read.reset();
        BOOST_REQUIRE(f.content.inspectContent(c, *owner.lease, ObjectFile{ f.blob }, p, InspectionMode::Full));
        f.reopen();
        BOOST_CHECK(f.point().seal == p.seal);
        auto bytes = readFile(path / b.storageKey());
        bytes.back() ^= 1;
        std::ofstream(path / b.storageKey(), std::ios::binary) << bytes;
        BOOST_CHECK(!f.disk->openBackup(c, path));
        BOOST_REQUIRE(f.content.inspectContent(c, *owner.lease, ObjectFile{ f.blob }, p, InspectionMode::Full));
    }
}
// 修复前必须已有持久意图，执行前重新比对两个尾槽。
BOOST_AUTO_TEST_CASE(repair_requires_persisted_intent_and_rechecks_both_slots) {
    for (bool encrypted : { false, true }) {
        Offline f(encrypted, 41);
        f.confirm(f.patch(17));
        f.patch(40);
        auto p = f.point();
        auto versions = f.window({ 0, encrypted ? 1u : 0u });
        std::string bytes;
        for (auto v : versions.versions) bytes.append(reinterpret_cast<const char*>(v.data()), v.size());
        f.db.reset();
        auto& c = f.call;
        auto observation = maintained(f.content.inspectContent(c, f.lease, TemporaryFile{ f.id }, p, InspectionMode::Full));
        TruncateUnconfirmedTail t{ f.id, f.u.generation, p.confirmed, observation.main, p, digest(bytes), observation.slotA, observation.slotB };
        MaintenanceAction action{ bootstrapId<MaintenanceActionId>(9), t, take(storage::contentTailPostcondition(t)) };
        MaintenanceRun run{ bootstrapId<MaintenanceRunId>(10),
                            bootstrapId<MaintenancePlanId>(13),
                            f.seed.identity.instanceId,
                            digest("plan"),
                            f.now,
                            f.now,
                            false,
                            {} };
        MaintenancePlan plan{ run.plan,
                              run.instance,
                              kContentSchemaVersion,
                              kContentInstanceFormat,
                              kContentPlanFormat,
                              { digest("meta"), digest("files") },
                              InspectionMode::Full,
                              {},
                              { action } };
        plan.inspection.content = f.keys.binding();
        BOOST_REQUIRE(validateContentPlan(plan));
        BOOST_CHECK(!f.disk->truncateTail(c, f.lease, t));
        auto repair = take(makeSqliteMetadataRepair(f.keys));
        auto session = maintained(repair->open(c, f.lease));
        auto tx = maintained(session->beginWrite(c));
        BOOST_REQUIRE(tx->insertRun(c, run));
        BOOST_REQUIRE(tx->prepareAction(c, run.id, { {}, action, MaintenanceActionState::Prepared, {}, f.now, f.now, {} }));
        BOOST_REQUIRE(tx->commit(c));
        tx.reset();
        session.reset();
        f.cancelled = true;
        BOOST_CHECK(!f.disk->truncateTail(c, f.lease, t));
        f.cancelled = false;
        auto wrong = t;
        wrong.versionDigest = digest("bad");
        BOOST_CHECK(!f.disk->truncateTail(c, f.lease, wrong));
        BOOST_REQUIRE(f.disk->truncateTail(c, f.lease, t));
        MaintenanceEvidenceBinding binding{ run.instance, run.id, run.plan, run.planDigest, action.id, {} };
        auto evidence = maintained(f.disk->verifyAction(c, f.lease, binding, action));
        BOOST_CHECK_EQUAL(evidence.files.size(), 1);
        BOOST_CHECK(evidence.quality == MaintenanceEvidenceQuality::Durable);
        session = maintained(repair->open(c, f.lease));
        for (auto state : { MaintenanceActionState::Applied, MaintenanceActionState::Verified }) {
            auto check = maintained(f.disk->verifyAction(c, f.lease, binding, action));
            auto write = maintained(session->beginWrite(c));
            BOOST_REQUIRE(write->advanceAction(c, run.id, action.id, binding.actionRevision, state, check, f.now));
            BOOST_REQUIRE(write->commit(c));
            binding.actionRevision = binding.actionRevision.add(1).value();
        }
        binding.action = bootstrapId<MaintenanceActionId>(1);
        BOOST_CHECK(!f.disk->verifyAction(c, f.lease, binding, action));
    }
}

/// 对真实文件操作计数并在指定读写或同步时点注入失败。
struct Faults : storage::detail::FileOperations {
    bool noSpace = false, failSync = false, failDirectory = false;
    int removals = 0, directorySyncs = 0;
    int remove(int fd, const char* name) override {
        ++removals;
        return FileOperations::remove(fd, name);
    }
    int writes = 0, reads = 0, lastReadFd = -1;
    off_t readEnd = 0;
    std::int64_t bytesRead = 0;
    bool prematureEnd = false;
    ssize_t read(int fd, void* data, std::size_t n, off_t at) override {
        ++reads;
        lastReadFd = fd;
        if (prematureEnd) return 0;
        auto size = FileOperations::read(fd, data, std::min<std::size_t>(n, 29), at);
        if (size > 0) {
            readEnd = std::max(readEnd, at + size);
            bytesRead += size;
        }
        return size;
    }
    ssize_t write(int fd, const void* data, std::size_t n, off_t at) override {
        if (noSpace && writes) {
            errno = ENOSPC;
            return -1;
        }
        ++writes;
        return FileOperations::write(fd, data, std::min<std::size_t>(n, 31), at);
    }
    int sync(int fd, bool data) override {
        if (!data) ++directorySyncs;
        if ((failSync && data) || (failDirectory && !data)) {
            errno = EIO;
            return -1;
        }
        return FileOperations::sync(fd, data);
    }
};
/// 记录实际交给 SQLite 的版本范围，原样转发读请求及结果。
struct ProbeIndex final : ContentIndex {
    std::unique_ptr<ContentIndex> db;
    std::vector<VersionRange> windows;
    explicit ProbeIndex(std::unique_ptr<ContentIndex> source) : db(std::move(source)) {}
    Result<ContentCheckpoint> checkpoint(const TransferFileKey& key) override { return db->checkpoint(key); }
    Result<VersionWindow> versions(ContentId id, VersionRange range) override {
        windows.push_back(range);
        return db->versions(id, range);
    }
};
/// 用可控时钟单独检查读块预算，避免宿主调度延迟影响边界。
struct ProbeFile final : PreviewInput {
    TransferFileStore& reader;
    TransferFileHandle& handle;
    FileLength length;
    TransferBlock block;
    ProbeFile(TransferFileStore& store, TransferFileHandle& file, FileLength size) : reader(store), handle(file), length(size) {}
    FileLength size() const noexcept override { return length; }
    std::chrono::steady_clock::time_point now() const noexcept override { return {}; }
    Result<std::string_view> read(PreviewRead part) override {
        if (reader.read(handle, part.offset(), part.count(), block).index()) return ErrorCode::IntegrityError;
        return std::string_view(reinterpret_cast<const char*>(block.bytes.data()), block.size);
    }
};
// 通过下载使用的文件端口读取受限前缀。每次底层最多返回 29 字节，探测不得读取第二块。
BOOST_AUTO_TEST_CASE(preview_prefix_random_ranges_and_handle_lifetime) {
    for (bool encrypted : { false, true }) {
        constexpr auto far = 128 * kContentBlockBytes;
        Pipeline f(encrypted, far + kContentBlockBytes + 7);
        f.confirm(f.patch(f.desc.length.value()));
        auto blob = f.publish();
        auto ops = std::make_shared<Faults>();
        auto& lease = *f.owner->lease;
        auto& keys = *f.owner->protection;
        auto factory = take(storage::detail::makeContentFactory(ops));
        auto index = std::make_unique<ProbeIndex>(take(openSqliteContentIndex(lease, keys)));
        auto& windows = index->windows;
        ContentTransfer transfer(take(factory->open(lease, keys)), std::move(index),
                                 take(storage::openLocalTransferUtilities(lease, keys)));
        TransferFileStore& reader = transfer;
        auto file = std::get<OwnedTransferFile>(reader.open(ObjectFile{ blob.id }, false));
        TransferBlock out;
        BOOST_CHECK_EQUAL(ops->bytesRead, encrypted ? kContentHeaderBytes + kContentSealBytes : 0);
        BOOST_CHECK(windows.empty());
        auto check = [&](std::int64_t start, std::size_t size) {
            windows.clear();
            ops->bytesRead = 0;
            BOOST_REQUIRE(!reader.read(*file, offset(start), size, out).index());
            BOOST_REQUIRE_EQUAL(out.size, size);
            BOOST_CHECK(std::equal(out.bytes.data(), out.bytes.data() + size, f.data.data() + start));
            if (encrypted) {
                const auto first = start / kContentBlockBytes;
                const auto past = (start + static_cast<std::int64_t>(size) - 1) / kContentBlockBytes + 1;
                BOOST_REQUIRE_EQUAL(windows.size(), 1U);
                BOOST_CHECK_EQUAL(windows[0].first, first);
                BOOST_CHECK_EQUAL(windows[0].count, static_cast<std::size_t>(past - first));
                auto bytes = std::min(f.desc.length.value(), past * kContentBlockBytes) - first * kContentBlockBytes;
                BOOST_CHECK_EQUAL(ops->bytesRead, bytes + (past - first) * kContentRecordOverhead);
            } else {
                BOOST_CHECK(windows.empty());
                BOOST_CHECK_EQUAL(ops->bytesRead, static_cast<std::int64_t>(size));
            }
        };
        ops->reads = 0;
        ops->readEnd = 0;
        check(0, PreviewProbe::required(blob.size));
        BOOST_CHECK_EQUAL(out.size, 32768U);
        BOOST_CHECK_GT(ops->reads, 1);
        BOOST_CHECK_EQUAL(ops->readEnd, encrypted ? kContentHeaderBytes + kContentBlockBytes + kContentRecordOverhead : kContentBlockBytes);
        BOOST_REQUIRE(PreviewProbe::from(blob.size, { reinterpret_cast<const char*>(out.bytes.data()), out.size }));
        check(far, kContentBlockBytes);
        check(far + kContentBlockBytes, 7);
        check(far - 2, 4);
        check(far, kContentBlockBytes);
        check(65535, 8);
        check(32767, 17);
        check(4099, 59);
        // 每次实际读取都重新计费。第 17 次请求应在进入索引和文件前被拒绝。
        ProbeFile input(reader, *file, blob.size);
        PreviewBudget budget(input);
        windows.clear();
        ops->bytesRead = 0;
        for (std::size_t i = 0; i < PreviewLimits::blocks; ++i) {
            auto sample = budget.sample(i % 2 ? far : 0);
            BOOST_REQUIRE(sample && std::holds_alternative<std::string_view>(sample.value()));
            BOOST_CHECK_EQUAL(std::get<std::string_view>(sample.value()).size(), kContentBlockBytes);
        }
        auto limit = budget.sample(0);
        BOOST_REQUIRE(limit && std::holds_alternative<PreviewUnsupported>(limit.value()));
        BOOST_CHECK_EQUAL(windows.size(), encrypted ? PreviewLimits::blocks : 0U);
        BOOST_CHECK_EQUAL(ops->bytesRead, static_cast<std::int64_t>(PreviewLimits::blocks) * (kContentBlockBytes + (encrypted ? kContentRecordOverhead : 0)));
        auto fd = ops->lastReadFd;
        BOOST_REQUIRE(::fcntl(fd, F_GETFD) >= 0);
        file.reset();
        BOOST_CHECK(::fcntl(fd, F_GETFD) == -1 && errno == EBADF);

        auto path = f.root / ".anof" / blob.storageKey();
        if (encrypted) {
            auto bytes = readFile(path);
            bytes[kContentHeaderBytes + kContentBlockBytes + kContentRecordOverhead + kContentVersionBytes] ^= 1;
            std::ofstream(path, std::ios::binary) << bytes;
            file = std::get<OwnedTransferFile>(reader.open(ObjectFile{ blob.id }, false));
            check(0, PreviewProbe::required(blob.size));
            auto failed = reader.read(*file, offset(32767), 2, out);
            BOOST_CHECK(std::get<TransferFileError>(failed) == TransferFileError::Integrity);
            BOOST_CHECK_EQUAL(out.size, 0U);
            file.reset();
        }
        file = std::get<OwnedTransferFile>(reader.open(ObjectFile{ blob.id }, false));
        ops->prematureEnd = true;
        auto shortRead = reader.read(*file, offset(far), kContentBlockBytes, out);
        BOOST_CHECK(std::get<TransferFileError>(shortRead) == TransferFileError::Integrity);
        BOOST_CHECK_EQUAL(out.size, 0U);
        fd = ops->lastReadFd;
        file.reset();
        BOOST_CHECK(::fcntl(fd, F_GETFD) == -1 && errno == EBADF);
        ops->prematureEnd = false;
        fs::resize_file(path, 13);
        auto result = reader.open(ObjectFile{ blob.id }, false);
        BOOST_CHECK(std::get<TransferFileError>(result) == TransferFileError::Integrity);
    }
}
/// 保持追加句柄跨越提交，以操作计数区分原地清理和全量恢复。
struct AppendPipeline : Pipeline {
    std::shared_ptr<Faults> ops = std::make_shared<Faults>();
    std::unique_ptr<ContentFile> handle;
    explicit AppendPipeline(bool encrypted) : Pipeline(encrypted, 98309) {
        files = take(take(storage::detail::makeContentFactory(ops))->open(*owner->lease, *owner->protection));
    }
    fs::path part(const char* suffix) { return root / ".anof/uploads" / (id.toString() + ".part" + suffix); }
    ContentAppendFile& append() { return dynamic_cast<ContentAppendFile&>(*handle); }
    /// 只统计数据库确认之后的文件调用，重复清理必须被拒绝。
    void finish(std::int64_t end) {
        auto old = point().slot;
        auto receipt = commitPatch(end, handle);
        int reads = ops->reads, removals = ops->removals, syncs = ops->directorySyncs;
        take(append().finishCommittedPatch(receipt));
        BOOST_CHECK(append().finishCommittedPatch(receipt).index());
        BOOST_CHECK(append().syncPatch(u.generation).index());
        BOOST_CHECK_EQUAL(ops->reads, reads);
        BOOST_CHECK_EQUAL(ops->removals - removals, old != TailSlot::None);
        BOOST_CHECK_EQUAL(ops->directorySyncs - syncs, old != TailSlot::None);
        handle.reset();
        BOOST_CHECK_EQUAL(fs::exists(part(".a")), receipt.point.slot == TailSlot::A);
        BOOST_CHECK_EQUAL(fs::exists(part(".b")), receipt.point.slot == TailSlot::B);
    }
};
// 正常提交后交替使用尾槽，只清理旧槽且不重读已确认前缀。
BOOST_AUTO_TEST_CASE(committed_cleanup_rotates_slots_without_reading_prefix) {
    for (bool encrypted : { false, true }) {
        AppendPipeline f(encrypted);
        for (auto end : { 65537, 65538, 65539, 98304, 98305, 98309 }) {
            f.finish(end);
            BOOST_CHECK_EQUAL(f.point().confirmed.value(), end);
        }
        BOOST_CHECK_EQUAL(f.ops->removals, encrypted ? 4 : 0);
        f.publish();
    }
}
// 错误回执或文件替换均消耗一次清理机会，不能误删原槽。
BOOST_AUTO_TEST_CASE(bad_receipt_or_replaced_file_consumes_cleanup_without_removal) {
    AppendPipeline f(true);
    f.finish(65537);
    for (auto suffix : { "receipt", "", ".a", ".b", "missing" }) {
        auto receipt = f.commitPatch(f.u.durableOffset.value() + 1, f.handle);
        auto bad = receipt;
        auto path = f.part(suffix);
        auto saved = f.part(".saved");
        const auto removals = f.ops->removals;
        if (std::string_view(suffix) == "receipt")
            bad.changed.versions.front().front() ^= 1;
        else {
            if (std::string_view(suffix) == "missing") path = f.part(".b");
            fs::rename(path, saved);
            if (std::string_view(suffix) != "missing") fs::copy_file(saved, path);
        }
        BOOST_CHECK(f.append().finishCommittedPatch(bad).index());
        if (fs::exists(saved)) fs::rename(saved, path);
        BOOST_CHECK(f.append().finishCommittedPatch(receipt).index());
        BOOST_CHECK_EQUAL(f.ops->removals, removals);
        BOOST_CHECK(fs::exists(f.part(".a")) && fs::exists(f.part(".b")));
        f.handle.reset();
        f.recover();
        BOOST_CHECK(f.point().confirmed == receipt.point.confirmed);
    }
}
// 旧槽删除后的同步失败不能撤销提交，须按确认点完整恢复。
BOOST_AUTO_TEST_CASE(old_slot_sync_failure_keeps_committed_offset_and_requires_full_recovery) {
    AppendPipeline f(true);
    f.finish(65537);
    auto receipt = f.commitPatch(65538, f.handle);
    f.ops->failDirectory = true;
    BOOST_CHECK(std::get<ContentError>(f.append().finishCommittedPatch(receipt)) == ContentError::UnknownEffect);
    f.ops->failDirectory = false;
    BOOST_CHECK(f.append().finishCommittedPatch(receipt).index());
    BOOST_CHECK(!fs::exists(f.part(".a")) && fs::exists(f.part(".b")));
    f.handle.reset();
    f.reopen();
    auto saved = take(take(f.db->beginTransferRead())->uploads().find(f.id));
    BOOST_REQUIRE(saved && saved->durableOffset == receipt.point.confirmed && saved->generation == receipt.generation);
    auto recovery = take(f.files->openContent(TemporaryFile{ f.id }, f.point(), ContentAccess::Recover, f.empty));
    BOOST_CHECK(!dynamic_cast<ContentAppendFile*>(recovery.get()));
    BOOST_CHECK(recovery->reconcileAndSync().index());
    recovery.reset();
    auto reads = f.ops->reads;
    f.recover();
    BOOST_CHECK_GT(f.ops->reads, reads);
    f.finish(65539);
}
// 短读写、空间耗尽、同步失败和中断后均应保住已确认前缀。
BOOST_AUTO_TEST_CASE(short_io_enospc_sync_failure_and_crash_keep_confirmed_prefix) {
    Pipeline f(true, 65537);
    f.confirm(f.patch(17));
    auto faults = std::make_shared<Faults>();
    auto store = take(take(storage::detail::makeContentFactory(faults))->open(*f.owner->lease, *f.owner->protection));
    auto p = f.point();
    auto old = f.window({ 0, 1 });
    auto append = [&]() { return take(store->openContent(TemporaryFile{ f.id }, p, ContentAccess::Append, old)); };
    TransferBlock b;
    b.size = 65520;
    std::copy_n(f.data.data() + 17, b.size, b.bytes.begin());
    faults->noSpace = true;
    auto file = append();
    BOOST_CHECK(std::get<ContentError>(file->write(offset(17), b)) == ContentError::NoSpace);
    file.reset();
    f.recover();
    faults->noSpace = false;
    faults->failSync = true;
    file = append();
    b.size = 23;
    take(file->write(offset(17), b));
    BOOST_CHECK(std::get<ContentError>(file->syncPatch(f.u.generation)) == ContentError::UnknownEffect);
    file.reset();
    f.recover();
    faults->failSync = false;
    BOOST_CHECK(faults->reads > 3 && faults->writes > 1);
    auto child = ::fork();
    BOOST_REQUIRE(child >= 0);
    if (!child) {
        auto output = f.files->openContent(TemporaryFile{ f.id }, p, ContentAccess::Append, old);
        if (output.index()) ::_exit(1);
        b.size = 65520;
        if (std::get<0>(output)->write(offset(17), b).index() || std::get<0>(output)->syncPatch(f.u.generation).index()) ::_exit(2);
        ::_exit(0);
    }
    int status = 0;
    BOOST_REQUIRE(::waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    f.recover();
    f.recover();
    BOOST_REQUIRE_EQUAL(f.point().confirmed.value(), 17);
    BOOST_CHECK(f.window({ 0, 1 }).versions == old.versions);
    f.confirm(f.patch(65537));
    f.recover();
}
// 提交结果未知时先关闭旧连接，由新连接确定可清理的尾槽。
BOOST_AUTO_TEST_CASE(unknown_commit_requires_fresh_database_before_cleanup) {
    Pipeline f(true, 41);
    f.confirm(f.patch(17));
    auto change = f.patch(40);
    f.db.reset();
    auto db = take(SqliteConnection::open(f.root / ".anof/metadata.sqlite3", {}, SqliteOpenMode::Inspect));
    BOOST_REQUIRE(verifySqliteSchema(*db));
    bool active = false;
    {
        SqliteMetadataTransaction tx(*db, active, bootstrapBudget);
        BOOST_REQUIRE(tx.begin());
        BOOST_REQUIRE(tx.confirmPatch(f.id, change));
        auto next = f.u;
        next.durableOffset = change.end;
        next.generation = next.generation.add(1).value();
        BOOST_REQUIRE(tx.uploads().replace(f.id, { f.u.state, f.u.generation, f.u.durableOffset }, next));
        auto deny = [](void*, int op, const char*, const char*, const char*, const char*) {
            return op == SQLITE_TRANSACTION ? SQLITE_DENY : SQLITE_OK;
        };
        BOOST_REQUIRE_EQUAL(sqlite3_set_authorizer(db->handle(), deny, nullptr), SQLITE_OK);
        auto result = tx.commit();
        BOOST_REQUIRE(!result && result.error().code == ErrorCode::CommitOutcomeUnknown && !db->usable());
    }
    db.reset();
    f.recover();
    BOOST_REQUIRE_EQUAL(f.point().confirmed.value(), 17);
    f.confirm(f.patch(40));
    f.recover();
    BOOST_CHECK_EQUAL(f.point().confirmed.value(), 40);
}
// 提交已生效但回执丢失时保留两槽，重开后按新确认点选择。
BOOST_AUTO_TEST_CASE(lost_commit_acknowledgement_keeps_both_slots_until_reopen) {
    AppendPipeline f(true);
    f.finish(65537);
    auto change = f.patch(65538, f.handle);
    f.db.reset();
    auto db = take(SqliteConnection::open(f.root / ".anof/metadata.sqlite3", {}, SqliteOpenMode::Inspect));
    BOOST_REQUIRE(verifySqliteSchema(*db));
    bool active = false;
    auto next = f.u;
    next.durableOffset = change.end;
    next.generation = next.generation.add(1).value();
    {
        SqliteMetadataTransaction tx(*db, active, bootstrapBudget);
        BOOST_REQUIRE(tx.begin());
        BOOST_REQUIRE(tx.confirmPatch(f.id, change));
        BOOST_REQUIRE(tx.uploads().replace(f.id, { f.u.state, f.u.generation, f.u.durableOffset }, next));
        // 日志钩子在提交生效后才报错，不能用返回码推断旧槽仍是当前版本。
        sqlite3_wal_hook(db->handle(), [](void*, sqlite3*, const char*, int) { return SQLITE_IOERR; }, nullptr);
        auto result = tx.commit();
        BOOST_REQUIRE(!result && result.error().code == ErrorCode::CommitOutcomeUnknown && !db->usable());
    }
    f.handle.reset();
    db.reset();
    BOOST_REQUIRE(fs::exists(f.part(".a")) && fs::exists(f.part(".b")));
    f.recover();
    auto saved = take(take(f.db->beginTransferRead())->uploads().find(f.id));
    BOOST_REQUIRE(saved && saved->generation == next.generation && saved->durableOffset == change.end);
    BOOST_CHECK(f.point().slot == TailSlot::B && !fs::exists(f.part(".a")) && fs::exists(f.part(".b")));
    f.u = *saved;
    f.finish(65539);
}
// 空内容也能封口，遗忘上传历史不能删除已发布的内容身份。
BOOST_AUTO_TEST_CASE(empty_files_and_history_pruning_preserve_sealed_identity) {
    for (bool encrypted : { false, true }) {
        Pipeline f(encrypted, 0);
        auto b = f.publish();
        auto tx = take(f.db->beginDriveWrite());
        BOOST_REQUIRE(tx->uploads().eraseTerminal(f.id, f.u.generation, *f.u.forgetAfter));
        BOOST_REQUIRE(tx->commit());
        tx.reset();
        f.reopen();
        auto point = take(dynamic_cast<ContentReader&>(*take(f.db->beginTransferRead())).checkpoint(f.blob));
        BOOST_CHECK(point.content.id == b.contentId && point.seal == digest(""));
        auto stats = composition(f);
        BOOST_CHECK_EQUAL(stats.live.files.value(), 1);
        BOOST_CHECK_EQUAL(stats.content.uniqueBytes.value(), 0);
        BOOST_CHECK_EQUAL(stats.content.envelopeBytes.value(), encrypted ? 176 : 0);
        BOOST_CHECK_EQUAL(fs::file_size(f.root / ".anof" / b.storageKey()), encrypted ? 176u : 0u);
        take(f.files->openContent(ObjectFile{ f.blob }, point, ContentAccess::Read, f.empty));
    }
}
// 校验和不匹配时提交未封口的失败结果及审计，只归还一次预留。
BOOST_AUTO_TEST_CASE(checksum_failure_commits_unsealed_with_audit_and_releases_once) {
    for (bool encrypted : { false, true }) {
        Pipeline f(encrypted, 41, digest("different"));
        f.confirm(f.patch(41));
        f.advance(UploadState::Verifying);
        auto file = take(f.files->openContent(TemporaryFile{ f.id }, f.point(), ContentAccess::Verify, f.empty));
        BOOST_CHECK(!dynamic_cast<ContentAppendFile*>(file.get()));
        f.read(*file, f.point());
        file.reset();
        auto actual = digest(f.data);
        auto tx = take(f.db->beginDriveWrite());
        BOOST_CHECK(!dynamic_cast<ContentRepository&>(*tx).confirmSeal(f.id, f.u.generation, actual));
        BOOST_CHECK(!tx->commit());
        tx.reset();

        auto failed = f.u;
        failed.state = UploadState::Failed;
        failed.lastError = TransferFailure::ChecksumMismatch;
        failed.actualSha256 = actual;
        failed.cleanupPending = true;
        failed.terminalAt = f.now;
        failed.forgetAfter = f.now + std::chrono::hours(24);
        tx = take(f.db->beginDriveWrite());
        BOOST_REQUIRE(tx->quotas().releaseReservation(f.scope, f.quota));
        BOOST_REQUIRE(tx->nodeAccounting().releaseReservation(f.quota.nodes));
        BOOST_REQUIRE(tx->transferAudit().append({ TransferEventKind::Fail, f.seed.requestId, f.u.userId, f.id, f.now, failed.lastError }));
        f.replace(*tx, failed);
        tx.reset();
        f.reopen();
        auto check = [&](bool pending) {
            auto read = take(f.db->beginTransferRead());
            auto saved = take(read->uploads().find(f.id));
            BOOST_REQUIRE(saved && saved->state == UploadState::Failed && saved->cleanupPending == pending);
            BOOST_CHECK(saved->actualSha256 == actual && saved->original.expectedSha256 == failed.original.expectedSha256);
            BOOST_CHECK(saved->lastError == TransferFailure::ChecksumMismatch);
            BOOST_CHECK_EQUAL(take(read->storage().get()).reserved.value(), pending ? f.charge.reservation.value() : 0);
            auto db = take(SqliteConnection::open(f.root / ".anof/metadata.sqlite3", {}, SqliteOpenMode::Inspect));
            auto audit = take(SqliteStatement::prepare(*db, "SELECT kind, failure, upload_id, request_id FROM transfer_audit_events"));
            BOOST_REQUIRE(take(audit->step()));
            BOOST_CHECK_EQUAL(take(audit->integer(0)), static_cast<int>(TransferEventKind::Fail));
            BOOST_CHECK_EQUAL(take(audit->integer(1)), static_cast<int>(TransferFailure::ChecksumMismatch));
            BOOST_CHECK_EQUAL(take(audit->text(2)), f.id.toString());
            BOOST_CHECK_EQUAL(take(audit->text(3)), f.seed.requestId.toString());
            BOOST_CHECK(!take(audit->step()));
        };
        check(true);
        BOOST_REQUIRE(take(makeSqliteInstanceMaintenance(*f.owner->protection, { bootstrapBudget, {} }))->verify(*f.owner->lease));
        BOOST_CHECK(!f.point().seal);
        f.recover();
        take(f.files->removeContent(TemporaryFile{ f.id }, f.desc));
        tx = take(f.db->beginDriveWrite());
        auto generation = f.u.generation;
        BOOST_REQUIRE(dynamic_cast<ContentRepository&>(*tx).releaseContent(f.id, generation));
        BOOST_REQUIRE(tx->storage().releaseReservation(f.charge.reservation));
        failed.cleanupPending = false;
        f.replace(*tx, failed);
        tx.reset();
        f.reopen();
        tx = take(f.db->beginDriveWrite());
        BOOST_CHECK(!dynamic_cast<ContentRepository&>(*tx).releaseContent(f.id, generation));
        BOOST_CHECK(!tx->commit());
        tx.reset();
        check(false);
    }
}
// 尚未确认封口的上传不得提交为就绪。
BOOST_AUTO_TEST_CASE(ready_cannot_commit_without_confirmed_seal) {
    for (bool encrypted : { false, true }) {
        Pipeline f(encrypted, 41);
        f.confirm(f.patch(41));
        f.advance(UploadState::Verifying);
        auto tx = take(f.db->beginDriveWrite());
        auto next = f.u;
        next.state = UploadState::Ready;
        next.actualSha256 = digest(f.data);
        next.generation = f.u.generation.add(1).value();
        BOOST_REQUIRE(tx->uploads().replace(f.id, { f.u.state, f.u.generation, f.u.durableOffset }, next));
        BOOST_CHECK(!tx->commit());
        tx.reset();
        f.reopen();
        BOOST_CHECK(!f.point().seal);
        BOOST_CHECK(take(take(f.db->beginTransferRead())->uploads().find(f.id))->state == UploadState::Verifying);
    }
}
// 清理重入不得再次扣减预留或遗留版本页。
BOOST_AUTO_TEST_CASE(cleanup_releases_reservations_and_index_exactly_once) {
    Pipeline f(true, 41);
    f.confirm(f.patch(17));
    f.patch(40);
    auto tx = take(f.db->beginDriveWrite());
    auto next = f.u;
    next.state = UploadState::Cancelled;
    next.terminalAt = f.now;
    next.forgetAfter = f.now + std::chrono::hours(24);
    next.cleanupPending = true;
    BOOST_REQUIRE(tx->quotas().releaseReservation(f.scope, f.quota));
    BOOST_REQUIRE(tx->nodeAccounting().releaseReservation(f.quota.nodes));
    f.replace(*tx, next);
    auto page = take(f.files->contentInventory(InventoryArea::Uploads, PageSize::from(8).value(), {}));
    BOOST_REQUIRE_EQUAL(page.items.size(), 3);
    BOOST_CHECK(page.items[1].slot == TailSlot::A && page.items[2].slot == TailSlot::B);
    f.reopen();
    BOOST_CHECK(take(dynamic_cast<ContentReader&>(*take(f.db->beginTransferRead())).unwrittenPhysicalBytes()) == f.charge.reservation);
    auto pending = composition(f);
    BOOST_CHECK_EQUAL(pending.uploads.active.value(), 0);
    BOOST_CHECK(pending.ledger.reserved == f.charge.reservation);
    for (int i = 0; i < 2; ++i) take(f.files->removeContent(TemporaryFile{ f.id }, f.desc));
    tx = take(f.db->beginDriveWrite());
    BOOST_REQUIRE(dynamic_cast<ContentRepository&>(*tx).releaseContent(f.id, f.u.generation));
    BOOST_REQUIRE(tx->storage().releaseReservation(f.charge.reservation));
    next = f.u;
    next.cleanupPending = false;
    f.replace(*tx, next);
    tx.reset();
    f.reopen();
    BOOST_CHECK(!dynamic_cast<ContentReader&>(*take(f.db->beginTransferRead())).versions(f.desc.id, { 0, 1 }));
    BOOST_CHECK_EQUAL(take(take(f.db->beginTransferRead())->storage().get()).reserved.value(), 0);
}
// 交换文件、破坏标签、截短头部和误用密钥均不能通过认证。
BOOST_AUTO_TEST_CASE(reject_swapped_files_bad_tag_truncated_header_and_wrong_key) {
    Offline f(true, 32769);
    f.confirm(f.patch(32769));
    auto b = f.publish();
    auto p = f.point();
    auto path = f.root / ".anof" / b.storageKey();
    auto original = readFile(path);
    auto open = [&] { return f.files->openContent(ObjectFile{ f.blob }, p, ContentAccess::Read, f.empty); };
    for (auto pos : { 0u, 51u, 103u, static_cast<unsigned>(original.size() - 1) }) {
        auto changed = original;
        changed[pos] ^= 1;
        std::ofstream(path, std::ios::binary) << changed;
        BOOST_CHECK(open().index() == 1);
    }
    std::ofstream(path, std::ios::binary) << original.substr(0, 83);
    BOOST_CHECK(open().index() == 1);
    auto changed = original;
    changed[104 + 32808 + 24] ^= 1;
    std::ofstream(path, std::ios::binary) << changed;
    auto file = take(open());
    TransferBlock out;
    BOOST_CHECK(std::get<ContentError>(file->read(offset(32767), 2, f.window({ 0, 2 }), out)) == ContentError::Authentication);
    BOOST_CHECK(!out.size && out.bytes[0] == 0);
    BOOST_CHECK(!f.content.inspectContent(f.call, f.lease, ObjectFile{ f.blob }, p, InspectionMode::Full));
    auto wrong = f.cfg.content;
    wrong.keyFile = f.key("wrong");
    auto other = take(f.Fixture::keys->load(wrong, { f.root }, {}));
    BOOST_CHECK(take(storage::makeLocalContentFileFactory())->open(f.lease, *other).index() == 1);
    BOOST_CHECK(!openSqliteContentStore(f.lease, *other, { bootstrapBudget, {} }));
    BOOST_CHECK(std::holds_alternative<TransferFileError>(storage::openLocalTransferFileStore(f.root)));
    BOOST_CHECK(readFile(path) == changed);
}
// 外部密钥必须满足路径隔离、权限及精确长度要求。
BOOST_AUTO_TEST_CASE(external_key_permissions_size_and_exclusions) {
    Fixture f;
    auto cfg = f.cfg.content;
    auto reject = [&] { BOOST_REQUIRE(f.keys->load(cfg, { f.root }, {}).index() == 1); };
    auto path = cfg.keyFile;
    BOOST_REQUIRE_EQUAL(::chmod(path.c_str(), 0400), 0);
    take(f.keys->load(cfg, { f.root }, f.seed.identity.content));
    BOOST_REQUIRE_EQUAL(::chmod(path.c_str(), 0640), 0);
    reject();
    BOOST_REQUIRE_EQUAL(::chmod(path.c_str(), 0600), 0);
    fs::create_symlink(path, f.home.path / "link");
    cfg.keyFile = f.home.path / "link";
    reject();
    cfg.keyFile = path;
    BOOST_CHECK(f.keys->load(cfg, { f.home.path }, {}).index() == 1);
    for (auto n : { 0, 31, 32, 33 }) {
        std::ofstream(path, std::ios::binary) << std::string(static_cast<std::size_t>(n), n == 32 ? '\0' : 'x');
        reject();
    }
    fs::resize_file(path, 32);
    fs::create_hard_link(path, f.home.path / "hard");
    reject();
}

// 物理删除尚未确认时回收不能提前丢弃版本索引。
BOOST_AUTO_TEST_CASE(gc_preserves_index_until_physical_deletion_is_confirmed) {
    Pipeline f(true, 41);
    f.confirm(f.patch(41));
    auto blob = f.publish();
    f.db.reset();
    {
        auto db = take(SqliteConnection::open(f.root / ".anof/metadata.sqlite3", {}, SqliteOpenMode::Inspect));
        BOOST_REQUIRE(verifySqliteSchema(*db));
        bool active = false;
        SqliteMetadataTransaction tx(*db, active, bootstrapBudget);
        BOOST_REQUIRE(tx.begin());
        BOOST_REQUIRE(tx.uploads().eraseTerminal(f.id, f.u.generation, *f.u.forgetAfter));
        // 构造最后引用已移除的状态，树操作本身由 Drive 共享契约覆盖。
        BOOST_REQUIRE(db->execute("DELETE FROM nodes WHERE kind=1"));
        BOOST_REQUIRE(tx.nodeAccounting().releaseUsed(f.quota.nodes));
        BOOST_REQUIRE(tx.quotas().releaseUsed(f.scope, f.quota));
        auto unreferenced = take(tx.blobs().markUnreferenced(f.blob, {}, f.now));
        BOOST_REQUIRE(tx.blobs().markDeleting(f.blob, unreferenced.revision, take(blobGcDeadline(f.now))));
        BOOST_REQUIRE(tx.commit());
    }
    f.reopen();
    auto pending = composition(f);
    BOOST_CHECK_EQUAL(pending.content.uniqueObjects.value(), 0);
    BOOST_CHECK_EQUAL(pending.gc.pendingObjects.value(), 1);
    BOOST_CHECK(pending.gc.pendingBytes == f.charge.retained);
    BOOST_CHECK_EQUAL(f.window({ 0, 1 }).versions.size(), 1);
    auto record = take(take(f.db->beginDriveRead())->blobLifecycle().record(f.blob));
    BOOST_REQUIRE(record && record->chargedBytes == f.charge.retained);
    auto index = take(openSqliteContentIndex(*f.owner->lease, *f.owner->protection));
    BOOST_CHECK(take(index->checkpoint(ObjectFile{ f.blob })).content.id == f.desc.id);
    take(f.files->removeContent(ObjectFile{ f.blob }, f.desc));
    BOOST_CHECK(!fs::exists(f.root / ".anof" / blob.storageKey()));
    f.reopen();
    auto tx = take(f.db->beginDriveWrite());
    BOOST_REQUIRE(dynamic_cast<ContentRepository&>(*tx).releaseContent(f.blob));
    BOOST_REQUIRE(tx->blobs().eraseDeleting(f.blob, record->revision));
    BOOST_CHECK(take(index->checkpoint(ObjectFile{ f.blob })).content.id == f.desc.id);
    BOOST_REQUIRE(tx->storage().releaseRetained(f.charge.retained));
    BOOST_REQUIRE(tx->commit());
    BOOST_CHECK(!index->checkpoint(ObjectFile{ f.blob }));
    BOOST_CHECK(!index->versions(f.desc.id, { 0, 1 }));
    tx.reset();
    f.reopen();
    BOOST_CHECK(!dynamic_cast<ContentReader&>(*take(f.db->beginTransferRead())).versions(f.desc.id, { 0, 1 }));
    BOOST_CHECK_EQUAL(take(take(f.db->beginTransferRead())->storage().get()).retained.value(), 0);
}
// 规范化只清除副本的活动上传，原捕获仍可读取。
BOOST_AUTO_TEST_CASE(active_upload_normalization_only_changes_copy_and_capture_is_readable) {
    Offline f(true, 41);
    f.confirm(f.patch(17));
    auto p = f.point();
    f.db.reset();
    auto& c = f.call;
    auto capture = maintained(f.access->captureInspection(c, f.lease, f.work.path));
    auto inspection = take(makeSqliteMetadataInspection(f.keys));
    auto reader = maintained(inspection->open(c, *capture));
    auto facts = maintained(reader->accounting(c));
    BOOST_REQUIRE(facts.complete && facts.provenReserved == f.charge.reservation);
    auto& content = dynamic_cast<ContentReader&>(*reader);
    auto disk = take(storage::makeLocalMaintenanceFileStore(f.keys, &content));
    auto& check = dynamic_cast<ContentMaintenance&>(*disk);
    BOOST_REQUIRE(check.inspectContent(c, f.lease, TemporaryFile{ f.id }, take(content.checkpoint(f.id)), InspectionMode::Full));
    auto scan = maintained(disk->inventory(c, f.lease, InspectionMode::Quick));
    auto entries = maintained(scan->next(c, PageSize::from(8).value()));
    BOOST_REQUIRE_EQUAL(entries.size(), 1);
    auto dest = maintained(f.access->acquireDestination(c, f.root, f.work.path / "backup"));
    BOOST_REQUIRE(f.snapshot->exportConsistent(c, f.lease, *dest));
    auto exclusions = maintained(f.snapshot->normalizeBackup(c, *dest));
    BOOST_CHECK_EQUAL(exclusions.uploads.value(), 1);
    BOOST_REQUIRE(f.snapshot->verifyBackup(c, *dest));
    f.reopen();
    BOOST_REQUIRE(f.point().confirmed == p.confirmed);
    BOOST_CHECK_EQUAL(f.window({ 0, 1 }).versions.size(), 1);
}
// 旧分支被丢弃后不能再次使用，可信版本页损坏也必须拒绝。
BOOST_AUTO_TEST_CASE(retry_rejects_discarded_branch_and_corrupt_trusted_page) {
    Pipeline f(true, 41);
    f.confirm(f.patch(17));
    f.patch(40);
    auto path = f.root / ".anof/uploads" / (f.id.toString() + ".part.b");
    auto discarded = readFile(path);
    f.recover();
    f.data[20] = 'z';
    f.confirm(f.patch(40));
    f.recover();
    auto next = readFile(path);
    BOOST_REQUIRE(next != discarded);
    std::ofstream(path, std::ios::binary) << discarded;
    auto p = f.point();
    auto file = take(f.files->openContent(TemporaryFile{ f.id }, p, ContentAccess::Recover, f.empty));
    TransferBlock block;
    BOOST_CHECK(std::get<ContentError>(file->read({}, 40, f.window({ 0, 1 }), block)) == ContentError::Authentication);
    BOOST_CHECK(file->reconcileAndSync().index() == 1);
    file.reset();
    f.db.reset();
    auto db = take(SqliteConnection::open(f.root / ".anof/metadata.sqlite3"));
    BOOST_REQUIRE(db->execute("DELETE FROM content_versions"));
    db.reset();
    BOOST_CHECK(!openSqliteContentStore(*f.owner->lease, *f.owner->protection, { bootstrapBudget, {} }));
    BOOST_CHECK(readFile(path) == discarded);
}

// 密文长度损坏仍保留物理计费，重新可用前必须完成认证。
BOOST_AUTO_TEST_CASE(encrypted_length_damage_keeps_physical_charge_and_restoration_authenticates) {
    Offline f(true, 41);
    f.confirm(f.patch(41));
    auto b = f.publish();
    f.db.reset();
    auto path = f.root / ".anof" / b.storageKey();
    auto original = readFile(path);
    std::ofstream(path, std::ios::app | std::ios::binary) << "extra";
    auto& c = f.call;
    MaintenanceRun run{ bootstrapId<MaintenanceRunId>(10),
                        bootstrapId<MaintenancePlanId>(13),
                        f.seed.identity.instanceId,
                        digest("plan"),
                        f.now,
                        f.now,
                        false,
                        {} };
    auto repair = take(makeSqliteMetadataRepair(f.keys));
    for (int step = 0; step < 2; ++step) {
        if (step) std::ofstream(path, std::ios::binary) << original;
        auto current = maintained(f.disk->observe(c, f.lease, f.blob, InspectionMode::Quick));
        BOOST_REQUIRE(current);
        auto session = maintained(repair->open(c, f.lease));
        auto tx = maintained(session->beginWrite(c));
        if (!step) BOOST_REQUIRE(tx->insertRun(c, run));
        MarkBlobUnavailable broken{ f.blob, {}, { UnavailableReason::Length, current->evidence, {} } };
        VerifyRestoredBlob restored{ f.blob, Revision::from(2).value(), current->evidence, b.sha256 };
        MaintenanceAction action{ bootstrapId<MaintenanceActionId>(static_cast<unsigned>(step) + 1),
                                  step ? MaintenanceActionPayload(restored) : MaintenanceActionPayload(broken),
                                  digest("proof") };
        BOOST_REQUIRE(tx->prepareAction(c, run.id,
                                        { MaintenanceActionIndex::from(step).value(),
                                          action,
                                          MaintenanceActionState::Prepared,
                                          {},
                                          f.now,
                                          f.now,
                                          {} }));
        BOOST_REQUIRE(tx->commit(c));
        tx.reset();
        MaintenanceEvidenceBinding binding{ run.instance, run.id, run.plan, run.planDigest, action.id, {} };
        auto evidence = maintained(f.disk->verifyAction(c, f.lease, binding, action));
        tx = maintained(session->beginWrite(c));
        if (step)
            BOOST_REQUIRE(tx->restoreAvailable(c, restored, evidence, f.now));
        else
            BOOST_REQUIRE(tx->markUnavailable(c, broken, evidence, f.now));
        BOOST_REQUIRE(tx->advanceAction(c, run.id, action.id, {}, MaintenanceActionState::Applied, evidence, f.now));
        BOOST_REQUIRE(tx->commit(c));
        tx.reset();
        session.reset();
        f.reopen();
        auto read = take(f.db->beginDriveRead());
        auto record = take(read->blobLifecycle().record(f.blob));
        BOOST_REQUIRE(record);
        BOOST_CHECK_EQUAL(record->chargedBytes.value(), f.charge.retained.value() + (step ? 0 : 5));
        BOOST_CHECK(take(read->storage().get()).retained == record->chargedBytes);
        read.reset();
        auto stats = composition(f);
        BOOST_CHECK_EQUAL(stats.gc.unavailableBytes.value(), step ? 0 : f.charge.retained.value() + 5);
        BOOST_CHECK_EQUAL(stats.live.logicalBytes.value(), 41);
        f.db.reset();
    }
}
// 待初始化、错误密钥或旧标记都不得触发文件修改。
BOOST_AUTO_TEST_CASE(pending_wrong_key_and_old_marker_do_not_mutate_files) {
    Fixture f;
    Directory target("/tmp");
    auto initializer = init(system::makeLinuxContentInitializer(f.cfg));
    auto pending = init(initializer->create(target.path, f.seed.identity));
    BOOST_REQUIRE(pending->writeConfiguration(f.cfg));
    pending.reset();
    auto file = target.path / ".anof/initialization.pending";
    auto before = readFile(file);
    fs::rename(f.cfg.content.keyFile, f.home.path / "saved");
    f.key("key");
    auto finish = init(system::makeLinuxContentInitializer());
    BOOST_CHECK(!finish->openPending(target.path));
    BOOST_CHECK(!fs::exists(target.path / ".anof/metadata.sqlite3") && readFile(file) == before);
    auto marker = f.root / ".anof/instance.json";
    auto legacy = "{\"instance_id\":\"" + f.seed.identity.instanceId.toString() + "\",\"format_version\":11}";
    std::ofstream(marker) << legacy;
    BOOST_CHECK(f.bindings->readBinding(*f.owner->lease).index() == 1);
    BOOST_CHECK(take(storage::makeLocalContentFileFactory())->open(*f.owner->lease, *f.owner->protection).index() == 1);
    BOOST_CHECK(readFile(marker) == legacy);
}
}  // namespace
}  // namespace anof::infrastructure::sqlite::testing
