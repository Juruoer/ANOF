#include <anof/domain/transfer/TransferPolicy.h>
#include <anof/infrastructure/persistence/sqlite/SqliteBlobRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteIdentitySql.h>
#include <anof/infrastructure/persistence/sqlite/SqliteSchema.h>
#include <anof/infrastructure/persistence/sqlite/SqliteUploadRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteValue.h>
#include <anof/infrastructure/persistence/sqlite/internal/ContentRows.h>
#include <anof/infrastructure/persistence/sqlite/internal/MaintenanceSql.h>
#include <anof/infrastructure/persistence/sqlite/internal/OfflineContent.h>
#include <anof/infrastructure/persistence/sqlite/internal/ShareEvidence.h>
#include <anof/infrastructure/system/internal/InstanceFiles.h>
#include <anof/infrastructure/system/internal/ManifestFormat.h>
#include <fcntl.h>
#include <sodium.h>
#include <unistd.h>

#include <algorithm>
#include <thread>

namespace anof::infrastructure::sqlite::detail {
namespace {
using Context = SqliteTransactionContext;
// 一个版本页可容纳的块数。局部更新必须保留同页未覆盖的前缀。
constexpr std::int64_t width = 128;
/// 移出成功值，失败交给外层 run 标记当前事务。
template <class T>
T get(Result<T> r) {
    if (!r) throw r.error();
    return std::move(r).value();
}
/// 在活动上下文中同步执行，将内部异常转换为事务失败。
template <class T, class Work>
Result<T> run(Context& ctx, Work work) {
    try {
        get(ctx.requireOpen());
        return work();
    } catch (Error e) {
        return ctx.fail(e);
    } catch (std::bad_alloc&) {
        return ctx.fail(ErrorCode::InternalError);
    }
}
/// 证据不一致默认按完整性错误处理，竞争条件由调用方指定。
void expect(bool condition, ErrorCode code = ErrorCode::IntegrityError) {
    if (!condition) throw Error{ code };
}
/// 取查询的首行供即时解码，缺行表示证据不完整。
std::unique_ptr<SqliteStatement> single(Context& ctx, std::string_view sql, std::initializer_list<Parameter> args = {}) {
    auto s = get(query(ctx, sql, args));
    expect(get(s->step()));
    return s;
}
/// 还原内容描述、确认偏移、尾槽和可选封口。
ContentCheckpoint point(Context& ctx, const char* field, const std::string& id) {
    auto s = single(ctx, std::string("SELECT id,format,length,confirmed,slot,seal FROM contents WHERE ") + field + "=?1", { id });
    auto format = get(s->integer(1)), slot = get(s->integer(4));
    expect(format >= 0 && format <= 1 && slot >= 0 && slot <= 2);
    ContentCheckpoint p{ { get(readId<ContentId>(*s, 0)), static_cast<ContentFormat>(format), get(readQuantity<FileLength>(*s, 2)) },
                         get(readQuantity<UploadOffset>(*s, 3)),
                         static_cast<TailSlot>(slot) };
    if (!get(s->isNull(5))) {
        auto raw = get(s->blob(5));
        std::array<unsigned char, 32> hash{};
        expect(raw.size() == hash.size());
        std::copy(raw.begin(), raw.end(), hash.begin());
        p.seal = Sha256(hash);
    }
    get(contentLayout(p));
    return p;
}
/// 要求上传存在，供条件变更复核当前代次和状态。
Upload upload(Context& ctx, UploadId id) {
    auto u = get(SqliteUploadRepository(ctx).find(id));
    expect(u.has_value(), ErrorCode::NotFound);
    return *u;
}
/// 读取指定内容的一页原始块版本。
std::vector<unsigned char> page(Context& ctx, ContentId id, std::int64_t index, std::int64_t count) {
    auto row = single(ctx, "SELECT versions FROM content_versions WHERE content_id=?1 AND page=?2", { id.toString(), index });
    auto data = get(row->blob(0));
    expect(static_cast<std::int64_t>(data.size()) == std::min(width, count - index * width) * kContentVersionBytes);
    return data;
}
/// 按增量改写涉及的版本页，保留旧确认点中无需替换的版本。
void updatePages(Context& ctx, const VersionWindow& delta, std::int64_t oldCount) {
    auto at = delta.first;
    auto it = delta.versions.begin();
    while (it != delta.versions.end()) {
        auto index = at / width;
        bool existing = index * width < oldCount;
        auto data = existing ? page(ctx, delta.id, index, oldCount) : std::vector<unsigned char>{};
        // 首次写入可能从页内旧尾块开始。只保留它之前的版本，再依次追加新尾块和跨页增量。
        data.resize(static_cast<std::size_t>(at % width * kContentVersionBytes));
        do {
            data.insert(data.end(), it->begin(), it->end());
            ++it;
            ++at;
        } while (it != delta.versions.end() && at % width);
        auto sql = existing ? "UPDATE content_versions SET versions=?3 WHERE content_id=?1 AND page=?2"
                            : "INSERT INTO content_versions VALUES(?1,?2,?3)";
        get(one(ctx, write(ctx, sql, { delta.id.toString(), index, BlobParameter{ data.data(), data.size() } })));
    }
}

// 完成历史不再持有内容。发布改名后、元数据提交前仍由上传持有。
/// 按临时文件、发布中候选或正式对象定位同一内容。
ContentCheckpoint resolve(Context& ctx, ContentRows& rows, const TransferFileKey& key) {
    std::optional<UploadId> owner;
    if (auto* temp = std::get_if<TemporaryFile>(&key)) {
        owner = temp->id;
    } else {
        auto id = std::get<ObjectFile>(key).id;
        auto q = single(ctx,
                        "SELECT NULL FROM blobs WHERE id=?1 UNION ALL "
                        "SELECT id FROM uploads WHERE pending_blob_id=?1 AND content_owner IS NOT NULL LIMIT 2",
                        { id.toString() });
        // 空列表示正式对象，非空列表示发布中的上传。再取一行是为了拒绝同一对象名同时属于两者。
        if (!get(q->isNull(0))) owner = get(readId<UploadId>(*q, 0));
        expect(!get(q->step()));
        if (!owner) return get(rows.checkpoint(id));
    }
    auto u = upload(ctx, *owner);
    expect(!isTerminal(u.state) || u.cleanupPending);
    if (std::holds_alternative<ObjectFile>(key)) {
        expect(u.state == UploadState::Committing ||
               (u.location == StagingLocation::Object && (u.state == UploadState::Ready || u.cleanupPending)));
    } else {
        expect(u.location == StagingLocation::Temporary || u.state == UploadState::Committing);
        if (u.pendingBlobId) {
            auto conflicts = single(ctx,
                                    "SELECT EXISTS(SELECT 1 FROM blobs WHERE id=?1) OR "
                                    "EXISTS(SELECT 1 FROM uploads WHERE pending_blob_id=?1 AND id<>?2 AND content_owner IS NOT NULL)",
                                    { u.pendingBlobId->toString(), owner->toString() });
            expect(!get(conflicts->integer(0)));
        }
    }
    auto p = point(ctx, "upload_id", owner->toString());
    expect(p.content.length == u.original.length && p.confirmed == u.durableOffset);
    if (u.lastError == TransferFailure::ChecksumMismatch)
        expect(!p.seal);
    else
        expect(p.seal == u.actualSha256);
    if (std::holds_alternative<ObjectFile>(key)) expect(p.seal.has_value());
    return p;
}

/// 在磁盘线程上查询已提交的内容确认点和块版本。每个索引独占一条只读连接。
/// 每次读取用独立快照核对实例绑定并复制结果，调用之间不保留读事务。
class DiskIndex final : public ContentIndex {
    std::unique_ptr<SqliteConnection> db_;
    const ContentBinding binding_;
    const std::thread::id owner_ = std::this_thread::get_id();

    /// 在新快照中核对绑定并执行读取。回调只在当前线程运行，结果不得借用行或事务。
    template <class T, class Work>
    Result<T> read(Work work) {
        if (owner_ != std::this_thread::get_id()) return ErrorCode::InvalidArgument;
        if (!db_) return ErrorCode::InternalError;
        auto snapshot = [&]() -> Result<T> {
            bool active = false;
            Context ctx(*db_, active);
            auto begun = ctx.beginRead();
            if (!begun) return begun.error();
            return run<T>(ctx, [&] {
                ContentRows rows(ctx);
                expect(get(rows.contentBinding()) == binding_);
                return work(ctx, rows);
            });
        };
        auto result = snapshot();
        // 快照退出后才检查连接状态，清理失败时丢弃连接而非复用旧视图。
        if (!db_->usable() || db_->inTransaction()) {
            db_.reset();
            return ErrorCode::InternalError;
        }
        return result;
    }

public:
    DiskIndex(std::unique_ptr<SqliteConnection> db, ContentBinding binding) : db_(std::move(db)), binding_(binding) {}
    Result<ContentCheckpoint> checkpoint(const TransferFileKey& key) override {
        return read<ContentCheckpoint>([&](Context& ctx, ContentRows& rows) {
            auto p = resolve(ctx, rows, key);
            expect(p.content.format == binding_.format);
            return p;
        });
    }
    Result<VersionWindow> versions(ContentId id, VersionRange range) override {
        return read<VersionWindow>([&](Context& ctx, ContentRows& rows) {
            auto q = single(ctx,
                            "SELECT c.upload_id,c.blob_id,u.pending_blob_id FROM contents c "
                            "LEFT JOIN uploads u ON u.id=c.upload_id WHERE c.id=?1",
                            { id.toString() });
            auto key = [&]() -> TransferFileKey {
                if (!get(q->isNull(1))) return ObjectFile{ get(readId<BlobId>(*q, 1)) };
                if (!get(q->isNull(2))) return ObjectFile{ get(readId<BlobId>(*q, 2)) };
                return TemporaryFile{ get(readId<UploadId>(*q, 0)) };
            }();
            auto p = resolve(ctx, rows, key);
            expect(p.content.id == id && p.content.format == binding_.format);
            return get(rows.versions(id, range));
        });
    }
};
}  // namespace

Result<void> insertBinding(Context& ctx, ContentBinding binding) {
    if (!binding.valid()) return ctx.fail(ErrorCode::InvalidArgument);
    const auto key = binding.keyId ? binding.keyId->toString() : std::string{};
    return one(ctx, write(ctx, "INSERT INTO content_binding VALUES(1,?1,?2)",
                          { static_cast<std::int64_t>(binding.format), binding.keyId ? Parameter(key) : Parameter(nullptr) }));
}
Result<ContentBinding> ContentRows::contentBinding() {
    return run<ContentBinding>(ctx_, [&] {
        auto s = single(ctx_, "SELECT format,key_id FROM content_binding WHERE singleton=1");
        auto format = get(s->integer(0));
        expect(format == 0 || format == 1);
        ContentBinding binding{ static_cast<ContentFormat>(format) };
        if (!get(s->isNull(1))) {
            auto key = get(s->text(1));
            auto parsed = Sha256::parse(key);
            expect(parsed && parsed.value().toString() == key);
            binding.keyId = parsed.value();
        }
        expect(binding.valid());
        return binding;
    });
}
Result<ContentCheckpoint> ContentRows::checkpoint(BlobId id) {
    return run<ContentCheckpoint>(ctx_, [&] {
        auto p = point(ctx_, "blob_id", id.toString());
        auto b = get(SqliteBlobRepository(ctx_).record(id));
        expect(b && b->content.contentId == p.content.id && b->content.format == p.content.format &&
               b->content.size == p.content.length && p.seal == b->content.sha256);
        return p;
    });
}
Result<ContentCheckpoint> ContentRows::checkpoint(UploadId id) {
    return run<ContentCheckpoint>(ctx_, [&] {
        auto u = upload(ctx_, id);
        if (u.state == UploadState::Completed && u.pendingBlobId) return get(checkpoint(*u.pendingBlobId));
        auto p = point(ctx_, "upload_id", id.toString());
        expect(u.original.length == p.content.length && p.confirmed == u.durableOffset);
        return p;
    });
}
Result<VersionWindow> ContentRows::versions(ContentId id, VersionRange range) {
    return run<VersionWindow>(ctx_, [&] {
        auto p = point(ctx_, "id", id.toString());
        auto count = get(contentLayout(p)).versions;
        expect(range.first >= 0 && range.count <= kContentWindowLimit && (range.count || !range.first) &&
                   range.first <= count - static_cast<std::int64_t>(range.count),
               ErrorCode::InvalidArgument);
        VersionWindow result{ id, range.first, {} };
        auto at = range.first;
        while (result.versions.size() < range.count) {
            auto data = page(ctx_, id, at / width, count);
            do {
                BlockVersion nonce{};
                std::copy_n(data.data() + at % width * kContentVersionBytes, nonce.size(), nonce.begin());
                result.versions.push_back(nonce);
                ++at;
            } while (at % width && result.versions.size() < range.count);
        }
        return result;
    });
}
Result<ByteCount> ContentRows::unwrittenPhysicalBytes() {
    return run<ByteCount>(ctx_, [&] {
        // 不能由逻辑偏移推知已物理分配的磁盘字节，按全额预留保守估计。
        auto s = single(ctx_, "SELECT coalesce(sum(reserved),0) FROM contents WHERE upload_id IS NOT NULL");
        return get(readQuantity<ByteCount>(*s, 0));
    });
}
Result<void> ContentRows::registerContent(UploadId id, const ContentDescriptor& c) {
    return run<void>(ctx_, [&]() -> Result<void> {
        auto u = upload(ctx_, id);
        expect(u.state == UploadState::Creating && !u.durableOffset.value() && u.original.length == c.length &&
               get(contentBinding()).format == c.format);
        auto charge = get(contentCharge(c.format, c.length));
        return one(
            ctx_,
            write(ctx_,
                  "INSERT INTO contents(id,format,length,confirmed,slot,upload_id,reserved) VALUES(?1,?2,?3,0,0,?4,?5)",
                  { c.id.toString(), static_cast<std::int64_t>(c.format), c.length.value(), id.toString(),
                    charge.reservation.value() }));
    });
}
Result<void> ContentRows::confirmPatch(UploadId id, const ContentPatch& patch) {
    return run<void>(ctx_, [&]() -> Result<void> {
        auto u = upload(ctx_, id);
        expect(u.state == UploadState::Open && !u.cancelRequested, ErrorCode::Conflict);
        auto old = get(checkpoint(id));
        auto next = get(confirmContentPatch(old, u.generation, patch));
        // 版本页与确认点必须随上传进度一起提交，任一条件失败都要回滚整批。
        updatePages(ctx_, patch.changed, get(contentLayout(old)).versions);
        return one(ctx_, write(ctx_, "UPDATE contents SET confirmed=?1,slot=?2 WHERE upload_id=?3 AND id=?4 AND confirmed=?5 AND slot=?6",
                               { next.confirmed.value(), static_cast<std::int64_t>(next.slot), id.toString(), old.content.id.toString(),
                                 old.confirmed.value(), static_cast<std::int64_t>(old.slot) }));
    });
}
Result<void> ContentRows::confirmSeal(UploadId id, UploadGeneration generation, const Sha256& hash) {
    return run<void>(ctx_, [&]() -> Result<void> {
        auto u = upload(ctx_, id);
        expect(u.state == UploadState::Verifying && !u.cancelRequested && u.generation == generation, ErrorCode::Conflict);
        auto p = get(checkpoint(id));
        expect(!p.seal && p.slot == TailSlot::None && p.confirmed.value() == p.content.length.value());
        expect(!u.original.expectedSha256 || *u.original.expectedSha256 == hash);
        return one(ctx_, write(ctx_, "UPDATE contents SET seal=?1 WHERE upload_id=?2 AND seal IS NULL",
                               { BlobParameter{ hash.bytes().data(), 32 }, id.toString() }));
    });
}
Result<void> ContentRows::publishContent(UploadId id, UploadGeneration generation, BlobId blob) {
    return run<void>(ctx_, [&]() -> Result<void> {
        auto u = upload(ctx_, id);
        expect(u.state == UploadState::Committing && u.generation == generation && !u.cancelRequested &&
                   u.pendingBlobId == blob,
               ErrorCode::Conflict);
        auto p = get(checkpoint(id));
        auto b = get(SqliteBlobRepository(ctx_).record(blob));
        expect(b && b->state == BlobState::Available && b->content.contentId == p.content.id && p.seal == u.actualSha256 &&
               p.seal == b->content.sha256 && b->content.size == p.content.length && b->content.format == p.content.format);
        // 发布只转移归属，保留原内容身份及所有已认证块的版本。
        return one(ctx_, write(ctx_, "UPDATE contents SET upload_id=NULL,blob_id=?1 WHERE upload_id=?2", { blob.toString(), id.toString() }));
    });
}
Result<void> ContentRows::releaseContent(UploadId id, UploadGeneration generation) {
    return run<void>(ctx_, [&]() -> Result<void> {
        auto u = upload(ctx_, id);
        expect(u.cleanupPending && u.generation == generation, ErrorCode::Conflict);
        return one(ctx_, write(ctx_, "DELETE FROM contents WHERE upload_id=?1", { id.toString() }));
    });
}
Result<void> ContentRows::releaseContent(BlobId id) {
    return run<void>(ctx_, [&]() -> Result<void> {
        auto b = get(SqliteBlobRepository(ctx_).record(id));
        expect(b && b->state == BlobState::Deleting, ErrorCode::Conflict);
        return one(ctx_, write(ctx_, "DELETE FROM contents WHERE blob_id=?1", { id.toString() }));
    });
}
Result<void> verifyContentRows(Context& ctx) {
    auto q = query(ctx, R"sql(SELECT 1 FROM contents c LEFT JOIN uploads u ON u.id=c.upload_id
        WHERE (c.upload_id IS NOT NULL AND (u.id IS NULL OR (u.state>=5 AND u.cleanup_pending=0) OR
          c.sealed_hash<>u.expected_seal OR (u.state IN (3,4) AND c.seal IS NULL) OR
          (u.state<3 AND c.seal IS NOT NULL) OR (u.last_error=4 AND c.seal IS NOT NULL)))
        OR (SELECT count(*) FROM content_versions v WHERE v.content_id=c.id) <> c.format*((c.confirmed+4194303)/4194304)
        OR EXISTS(SELECT 1 FROM content_versions v WHERE v.content_id=c.id AND
           length(v.versions)<>24*min(128,(c.confirmed+32767)/32768-v.page*128)) LIMIT 1)sql");
    if (!q) return q.error();
    auto row = q.value()->step();
    if (!row || row.value()) return ctx.fail(ErrorCode::IntegrityError);
    return {};
}
}  // namespace anof::infrastructure::sqlite::detail

namespace anof::infrastructure::sqlite::detail {
Result<std::unique_ptr<OfflineContent>> OfflineContent::open(const std::filesystem::path& root, ContentBinding binding,
                                                             const BackupManifest* manifest, bool restored) {
    auto dir = system::detail::openInstanceRoot(root);
    if (!dir) return dir.error();
    // 这里可能和修复会话共用同一进程。不能另开再关闭主库 fd，避免释放 SQLite 的 POSIX 锁。
    for (auto name : { "metadata.sqlite3", "metadata.sqlite3-wal", "metadata.sqlite3-shm", "metadata.sqlite3-journal" }) {
        struct stat status {};
        const bool main = std::string_view(name) == "metadata.sqlite3";
        if (::fstatat(dir.value().rootFd.get(), name, &status, AT_SYMLINK_NOFOLLOW)) {
            if (!main && errno == ENOENT) continue;
            return ErrorCode::IntegrityError;
        }
        if (!S_ISREG(status.st_mode) || status.st_nlink != 1 || status.st_uid != ::geteuid() || (status.st_mode & 07777) != 0600 ||
            (!main && manifest)) return ErrorCode::IntegrityError;
    }
    auto db = SqliteConnection::open(root / "metadata.sqlite3", {}, restored ? SqliteOpenMode::Inspect : SqliteOpenMode::BackupRead);
    if (!db) return db.error();
    if (manifest) {
        if (!verifySqliteSchema(*db.value())) return ErrorCode::IntegrityError;
    } else {
        auto marker = SqliteStatement::prepare(
            *db.value(),
            "SELECT version, (SELECT user_version FROM pragma_user_version) FROM schema_info WHERE singleton=1");
        if (!marker) return marker.error();
        auto row = marker.value()->step();
        if (!row || !row.value()) return ErrorCode::IntegrityError;
        auto version = marker.value()->integer(0);
        auto userVersion = marker.value()->integer(1);
        if (!version || !userVersion || version.value() != kSqliteSchemaVersion ||
            userVersion.value() != kSqliteSchemaVersion)
            return ErrorCode::IntegrityError;
    }
    auto result = std::make_unique<OfflineContent>(std::move(db).value());
    SqliteTransactionContext ctx(*result->db_, result->active_);
    if (!ctx.beginRead()) return ErrorCode::IntegrityError;
    auto actual = ContentRows(ctx).contentBinding();
    if (!actual || !(actual.value() == binding) || (manifest && !verifyContentRows(ctx))) return ErrorCode::IntegrityError;
    if (manifest) {
        if (!system::maintenance::checkManifest(*manifest) || !(manifest->content == binding)) return ErrorCode::IntegrityError;
        auto q = query(ctx,
                       "SELECT (SELECT count(*) FROM share_key)=?3 AND NOT EXISTS(SELECT 1 FROM share_credentials) AND NOT EXISTS(SELECT 1 FROM shares WHERE origin<>1+?3) AND NOT EXISTS(SELECT 1 FROM upload_deletions) AND "
                       "instance_id=?1 AND (SELECT count(*) FROM blobs)=?2 AND (SELECT count(*) FROM invite_key)=?3 "
                       "AND NOT EXISTS(SELECT 1 FROM uploads) AND NOT EXISTS(SELECT 1 FROM invites) AND NOT EXISTS(SELECT 1 FROM sessions) "
                       "AND NOT EXISTS(SELECT 1 FROM quarantine_entries) AND NOT EXISTS(SELECT 1 FROM maintenance_runs) "
                       "AND NOT EXISTS(SELECT 1 FROM blobs b WHERE state<>0 OR NOT EXISTS(SELECT 1 FROM nodes n WHERE n.blob_id=b.id)) "
                       "FROM instance_settings WHERE singleton=1",
                       { manifest->instance.toString(), manifest->objects.count.value(), std::int64_t(restored) });
        if (!q) return q.error();
        auto row = q.value()->step();
        if (!row || !row.value() || !q.value()->integer(0).value() || !maintenance::verifyRecordedAccounting(ctx))
            return ErrorCode::IntegrityError;
    }
    return result;
}
Result<ContentCheckpoint> OfflineContent::checkpoint(const TransferFileKey& key) {
    SqliteTransactionContext ctx(*db_, active_);
    if (!ctx.beginRead()) return ErrorCode::IntegrityError;
    if (auto* t = std::get_if<TemporaryFile>(&key)) return ContentRows(ctx).checkpoint(t->id);
    auto b = std::get<ObjectFile>(key).id;
    auto q = query(
        ctx,
        "SELECT upload_id FROM contents c JOIN uploads u ON u.id=c.upload_id WHERE u.pending_blob_id=?1 AND u.state IN (3,4)",
        { b.toString() });
    if (!q) return q.error();
    auto row = q.value()->step();
    if (!row) return row.error();
    if (row.value()) {
        auto id = readId<UploadId>(*q.value(), 0);
        if (!id) return id.error();
        return ContentRows(ctx).checkpoint(id.value());
    }
    return ContentRows(ctx).checkpoint(b);
}
Result<VersionWindow> OfflineContent::versions(ContentId id, VersionRange range) {
    SqliteTransactionContext ctx(*db_, active_);
    if (!ctx.beginRead()) return ErrorCode::IntegrityError;
    return ContentRows(ctx).versions(id, range);
}
Sha256 tailPostcondition(const TruncateUnconfirmedTail& t) {
    auto post = t;
    if (!post.checkpoint || !post.versionDigest || !contentLayout(*post.checkpoint)) throw std::invalid_argument("invalid tail");
    if (post.checkpoint->slot != TailSlot::A) post.slotA.reset();
    if (post.checkpoint->slot != TailSlot::B) post.slotB.reset();
    post.before.size = contentLayout(*post.checkpoint).value().mainBytes;
    post.before.mtimeNs = post.before.ctimeNs = 0;
    auto bytes = "ANOF-TAIL-2" + maintenance::encode(MaintenanceActionPayload{ post }).dump();
    std::array<unsigned char, 32> digest{};
    crypto_hash_sha256(digest.data(), reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size());
    return Sha256(digest);
}
Result<void> OfflineContent::quarantineIntent(const QuarantineEntry& entry) {
    SqliteTransactionContext ctx(*db_, active_);
    if (!ctx.beginRead()) return ErrorCode::IntegrityError;
    auto source = std::visit([](auto id) { return id.toString(); }, entry.source);
    auto sql =
        std::string(
            "SELECT 1 FROM quarantine_entries q JOIN maintenance_runs r ON r.plan_id=q.plan_id "
            "JOIN maintenance_actions a ON a.run_id=r.id AND a.id=q.action_id "
            "WHERE q.id=?1 AND q.source_area=?2 AND q.source_id=?3 AND q.evidence=?4 AND q.sha256=?5 AND q.charged_bytes=?6 "
            "AND q.state=0 AND q.plan_id=?7 AND q.action_id=?8 AND q.revision=?9 AND r.completed=0 AND a.state=0 AND a.payload=?10 AND ") +
        (entry.source.index() == 0
             ? "NOT EXISTS(SELECT 1 FROM blobs WHERE id=?3) AND NOT EXISTS(SELECT 1 FROM uploads WHERE pending_blob_id=?3)"
             : "NOT EXISTS(SELECT 1 FROM uploads WHERE id=?3)");
    QuarantineOrphan action{ entry.source, entry.id, entry.evidence, entry.sha256 };
    auto q = query(ctx, sql,
                   { entry.id.toString(), static_cast<std::int64_t>(entry.source.index()), source,
                     maintenance::encode(entry.evidence).dump(), entry.sha256.toString(), entry.chargedBytes.value(),
                     entry.plan.toString(), entry.action.toString(), entry.revision.value(),
                     maintenance::encode(MaintenanceActionPayload{ action }).dump() });
    if (!q) return q.error();
    auto row = q.value()->step();
    if (!row || !row.value()) return ErrorCode::IntegrityError;
    return {};
}
Result<void> OfflineContent::intent(const TruncateUnconfirmedTail& t, const MaintenanceEvidenceBinding* binding) {
    SqliteTransactionContext ctx(*db_, active_);
    if (!ctx.beginRead() || !t.checkpoint || !t.versionDigest || t.checkpoint->seal || !contentLayout(*t.checkpoint) ||
        t.checkpoint->confirmed != t.confirmed) return ErrorCode::IntegrityError;
    auto u = SqliteUploadRepository(ctx).find(t.id);
    if (!u || !u.value() || u.value()->generation != t.generation || u.value()->durableOffset != t.confirmed ||
        u.value()->location != StagingLocation::Temporary || u.value()->cancelRequested || u.value()->cleanupPending)
        return ErrorCode::IntegrityError;
    auto q = query(ctx,
                   "SELECT r.id,a.id FROM maintenance_runs r JOIN maintenance_actions a ON a.run_id=r.id "
                   "WHERE (a.id=?2 OR (?2 IS NULL AND r.completed=0 AND a.state=0)) AND a.kind=1 AND a.payload=?1",
                   { maintenance::encode(MaintenanceActionPayload{ t }).dump(),
                     binding ? Parameter(binding->action.toString()) : Parameter(nullptr) });
    if (!q) return q.error();
    auto row = q.value()->step();
    if (!row || !row.value()) return ErrorCode::IntegrityError;
    auto rid = readId<MaintenanceRunId>(*q.value(), 0);
    auto aid = readId<MaintenanceActionId>(*q.value(), 1);
    if (!rid || !aid) return ErrorCode::IntegrityError;
    auto run = maintenance::readRun(ctx, rid.value());
    auto action = maintenance::readAction(ctx, rid.value(), aid.value());
    if (!run || !run.value() || !action || !action.value() ||
        action.value()->action.expectedPostcondition != tailPostcondition(t))
        return ErrorCode::IntegrityError;
    // 有回执时还要匹配原运行和动作版本，载荷相同不足以证明它是本次修复的结果。
    if (binding && (binding->instance != run.value()->instance || binding->run != rid.value() ||
                    binding->plan != run.value()->plan || binding->planDigest != run.value()->planDigest ||
                    binding->action != aid.value() || binding->actionRevision != action.value()->revision))
        return ErrorCode::IntegrityError;
    return {};
}
}  // namespace anof::infrastructure::sqlite::detail

namespace anof::infrastructure::sqlite {
Result<std::unique_ptr<ContentIndex>> openSqliteContentIndex(const InstanceLease& lease, const ContentProtection& keys, SqliteOptions options) {
    auto db = detail::openContentConnection(lease, keys, options, SqliteOpenMode::OnlineRead);
    if (!db) return db.error();
    return std::unique_ptr<ContentIndex>(new detail::DiskIndex(std::move(db).value(), keys.binding()));
}
}  // namespace anof::infrastructure::sqlite
