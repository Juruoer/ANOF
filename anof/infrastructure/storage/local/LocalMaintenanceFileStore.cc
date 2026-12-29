#include <anof/infrastructure/config/internal/ConfigurationText.h>
#include <anof/infrastructure/crypto/SodiumContentKeyStore.h>
#include <anof/infrastructure/persistence/sqlite/SqliteMaintenanceRead.h>
#include <anof/infrastructure/storage/local/LocalMaintenanceFileStore.h>
#include <anof/infrastructure/storage/local/internal/BackupEncoding.h>
#include <anof/infrastructure/storage/local/internal/ContentVerification.h>
#include <anof/infrastructure/storage/local/internal/MaintenanceFileTesting.h>
#include <anof/infrastructure/system/LinuxInstanceLock.h>
#include <anof/infrastructure/system/LinuxOfflineInstanceAccess.h>
#include <anof/infrastructure/system/internal/BoundedFileRead.h>
#include <anof/infrastructure/system/internal/DirectoryStream.h>
#include <anof/infrastructure/system/internal/InitializationFiles.h>
#include <anof/infrastructure/system/internal/InviteKeys.h>
#include <anof/infrastructure/system/internal/MaintenanceFiles.h>
#include <anof/infrastructure/system/internal/ManifestFormat.h>
#include <anof/infrastructure/system/internal/ShareKeys.h>
#include <dirent.h>
#include <fcntl.h>
#include <sodium.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <set>
namespace anof::infrastructure::storage {
namespace {
struct DirCloser {
    void operator()(DIR* p) const noexcept {
        if (p) ::closedir(p);
    }
};
namespace fs = system::detail;
namespace safe = system::maintenance;
namespace codec = maintenance;
using safe::OwnedFd;
/// 按行读取索引，避免把整个备份对象列表载入内存。
struct Lines {
    int fd;
    std::array<char, kMaintenanceBlockBytes> bytes{};
    std::size_t begin = 0, end = 0;
    /// 从当前读取位置解析下一条记录，保留跨缓冲区的行片段。
    Result<std::optional<std::string>> next() {
        std::string out;
        for (;;) {
            if (begin == end) {
                auto n = ::read(fd, bytes.data(), bytes.size());
                if (n < 0 && errno == EINTR) continue;
                if (n < 0) return fs::filesystemError(errno);
                if (!n) {
                    if (!out.empty()) return ErrorCode::IntegrityError;
                    return std::optional<std::string>{};
                }
                begin = 0;
                end = static_cast<std::size_t>(n);
            }
            char c = bytes[begin++];
            if (c == '\n') return std::optional<std::string>{ out };
            if (out.size() >= kBackupObjectLineBytes - 1) return ErrorCode::IntegrityError;
            out.push_back(c);
        }
    }
};
/// 在受控父目录中独占新建私有文件，不覆盖失败现场。
Result<OwnedFd> create(int parent, const char* name) {
    OwnedFd fd(::openat(parent, name, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC | O_NOFOLLOW, 0600));
    if (fd.get() < 0) return fs::filesystemError(errno);
    return fd;
}
/// 独占写入并同步文本文件，父目录项仍须由调用者同步。
Result<void> textFile(int parent, const char* name, const std::string& text, safe::Io* io = nullptr) {
    auto fd = create(parent, name);
    if (!fd) return fd.error();
    auto w = safe::writeAll(fd.value().get(), text.data(), text.size(), io);
    if (!w) return w.error();
    if (io ? io->sync(fd.value().get()) : ::fsync(fd.value().get())) return fs::filesystemError(errno);
    return {};
}
/// 按对象标识确定备份分片，写入时才允许补建目录。
Result<safe::Location> objectLocation(int root, const Blob& b, bool make) {
    auto objects = safe::directory(root, "objects", make);
    if (!objects) return objects.error();
    auto prefix = safe::directory(objects.value().get(), b.id.toString().substr(0, 2), make);
    if (!prefix) return prefix.error();
    return safe::Location{ std::move(prefix).value(), b.id.toString() };
}
/// 把源文件复制到指定位置并核对维护证据。
Result<void> copy(const MaintenanceContext& c, int source, int target, const char* name, const BackupFileDigest& expected,
                  safe::Io* io = nullptr) {
    auto out = create(target, name);
    if (!out) return out.error();
    auto actual = safe::hashCopy(c, source, out.value().get(), io);
    if (!actual) return actual.error();
    if (actual.value().size != expected.size || actual.value().sha256 != expected.sha256) return ErrorCode::IntegrityError;
    if ((io ? io->sync(out.value().get()) : ::fsync(out.value().get())) || (io ? io->sync(target) : ::fsync(target)))
        return fs::filesystemError(errno);
    return {};
}
/// 遍历目录检查实际文件集合，避免仅信任清单。
Result<std::size_t> scanFiles(int root, const std::set<std::string>& allowed) {
    std::size_t actual = 0;
    std::function<Result<void>(int, int, const std::string&)> scan = [&](int fd, int depth,
                                                                         const std::string& prefix) -> Result<void> {
        OwnedFd dup(::openat(fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
        DIR* dir = fs::openDirectoryStream(dup.get());
        if (!dir) return ErrorCode::InternalError;
        std::unique_ptr<DIR, DirCloser> owned(dir);
        for (;;) {
            errno = 0;
            auto* e = ::readdir(dir);
            if (!e) {
                if (errno) return ErrorCode::InternalError;
                break;
            }
            std::string name = e->d_name;
            if (name == "." || name == "..") continue;
            struct stat st {};
            if (::fstatat(fd, name.c_str(), &st, AT_SYMLINK_NOFOLLOW)) return ErrorCode::InternalError;
            if (depth == 0) {
                if (name == "objects") {
                    auto child = safe::directory(fd, name);
                    if (!child) return child.error();
                    auto r = scan(child.value().get(), 1, "");
                    if (!r) return r.error();
                } else {
                    if (allowed.find(name) == allowed.end()) return ErrorCode::IntegrityError;
                    auto f = fs::openPrivateFile(fd, name.c_str(), false);
                    if (!f) return f.error();
                }
            } else if (depth == 1) {
                if (name.size() != 2 || name.find_first_not_of("0123456789abcdef") != std::string::npos)
                    return ErrorCode::IntegrityError;
                auto child = safe::directory(fd, name);
                if (!child) return child.error();
                auto r = scan(child.value().get(), 2, name);
                if (!r) return r.error();
            } else {
                auto id = BlobId::parse(name);
                if (!id || name.substr(0, 2) != prefix) return ErrorCode::IntegrityError;
                auto f = fs::openPrivateFile(fd, name.c_str(), false);
                if (!f) return f.error();
                if (++actual > kBackupObjectLimit) return ErrorCode::IntegrityError;
            }
        }
        return {};
    };

    auto result = scan(root, 0, "");
    if (!result) return result.error();
    return actual;
}
/// 依照已验证的备份清单分页读取内容索引。备份源持有目录和清单，后续页须沿用同一备份源。
class Backup final : public MaintenanceBackupSource {
public:
    OperationId operation;
    std::filesystem::path path;
    OwnedFd root;
    BackupManifest value;
    std::shared_ptr<safe::Io> io;
    Backup(const MaintenanceContext& c, std::filesystem::path p, OwnedFd fd, BackupManifest m,
           std::shared_ptr<safe::Io> input)
        : operation(c.operationId), path(std::move(p)), root(std::move(fd)), value(std::move(m)), io(std::move(input)) {}
    const BackupManifest& manifest() const noexcept override { return value; }
    MaintenanceResult<Page<Blob, BlobId>> objects(const MaintenanceContext& call, PageSize size, std::optional<BlobId> after) override {
        auto entries = pageOfContent(call, size, after);
        if (!entries) return entries.error();
        Page<Blob, BlobId> page;
        for (const auto& entry : entries.value().items) page.items.push_back(entry.blob);
        page.next = entries.value().next;
        return page;
    }
    /// 从指定对象之后按页返回含物理摘要的内容记录。
    MaintenanceResult<Page<BackupContent, BlobId>> pageOfContent(const MaintenanceContext& call, PageSize size, std::optional<BlobId> after) {
        auto valid = validateMaintenanceCall(call, operation, MaintenanceStage::Verify);
        if (!valid) return valid.error();
        auto fd = fs::openPrivateFile(root.get(), "objects.jsonl", false);
        if (!fd) return safe::failure(call, MaintenanceStage::Verify, MaintenanceError::UnsafePath);
        auto indexDigest = safe::hashCopy(call, fd.value().get(), -1, io.get());
        if (!indexDigest && call.cancelled.load()) return safe::failure(call, MaintenanceStage::Verify, MaintenanceError::Cancelled);
        if (!indexDigest || indexDigest.value().size != value.objects.file.size ||
            indexDigest.value().sha256 != value.objects.file.sha256 || ::lseek(fd.value().get(), 0, SEEK_SET) < 0)
            return safe::failure(call, MaintenanceStage::Verify, MaintenanceError::IntegrityError);
        Lines lines{ fd.value().get() };
        Page<BackupContent, BlobId> page;
        for (;;) {
            if (call.cancelled.load()) return safe::failure(call, MaintenanceStage::Verify, MaintenanceError::Cancelled);
            auto line = lines.next();
            if (!line) return safe::failure(call, MaintenanceStage::Verify, MaintenanceError::IntegrityError);
            if (!line.value()) return page;
            auto json = codec::parseStrict(*line.value(), kBackupObjectLineBytes);
            if (!json) return safe::failure(call, MaintenanceStage::Verify, MaintenanceError::IntegrityError);
            auto b = codec::entry(json.value(), value);
            if (!b) return safe::failure(call, MaintenanceStage::Verify, MaintenanceError::IntegrityError);
            if (after && !(after.value() < b.value().blob.id)) continue;
            if (page.items.size() == static_cast<std::size_t>(size.value())) {
                page.next = page.items.back().blob.id;
                return page;
            }
            page.items.push_back(b.value());
        }
    }
};
/// 为离线检查、备份和恢复提供文件访问与目标发布。
/// 检查可借用捕获副本的内容读取器，备份与恢复通过暂存目标累积证据，封存后才能发布。
/// 保护对象与读取器由调用方保持有效，维护调用上下文只在单次调用内借用。
class Files final : public MaintenanceFileStore, public ContentMaintenance {
    const ContentProtection* keys_ = nullptr;
    ContentReader* capture_ = nullptr;
    /// 检查备份声明的内容模式和标识是否与当前保护对象相符。
    bool matches(const BackupManifest& m) const {
        return keys_ && system::maintenance::checkManifest(m) && m.content == keys_->binding();
    }
    /// 验证配置与目标路径对内容密钥的约束。
    bool validConfiguration(const InstanceConfiguration& cfg, const MaintenanceDestination& d) {
        if (!keys_) return true;
        auto store = crypto::makeSodiumContentKeyStore();
        return store && !std::holds_alternative<ContentError>(store.value()->load(cfg.content, { d.target(), d.staging() }, keys_->binding()));
    }
    /// 检查时优先使用捕获的版本索引，保持同一份元数据视图。
    MaintenanceResult<ContentObservation> inspectContent(const MaintenanceContext& c, const InstanceLease& lease,
                                                         const TransferFileKey& key, const ContentCheckpoint& point,
                                                         InspectionMode mode) override {
        if (!keys_) return bad(c);
        auto result = detail::checkContent(c, lease, *keys_, key, point, mode, nullptr, nullptr, capture_);
        if (!result) return bad(c, MaintenanceStage::Inspect);
        return result.value();
    }
    /// 完整核验原文，再复制物理字节并记录备份文件摘要。
    MaintenanceResult<BackupContent> copyContent(const MaintenanceContext& c, const InstanceLease& lease,
                                                 const MaintenanceDestination& d, const Blob& b,
                                                 const ContentCheckpoint& point, const FileEvidence& before) override {
        auto dest = safe::destination(d);
        if (!dest || dest.value()->sealed || dest.value()->failed || point.content.id != b.contentId || b.format != point.content.format ||
            b.size != point.content.length || point.seal != b.sha256) return bad(c);
        auto check = inspectContent(c, lease, ObjectFile{ b.id }, point, InspectionMode::Full);
        if (!check || !safe::same(check.value().main, before)) return bad(c);
        auto src = safe::locate(lease, b.id);
        if (!src) return bad(c);
        auto input = fs::openPrivateFile(src.value().parent.get(), src.value().name.c_str(), false);
        if (!input) return bad(c);
        auto evidence = safe::evidence(input.value().get());
        if (!evidence || !safe::same(evidence.value(), before)) return bad(c);
        auto target = objectLocation(dest.value()->stage.get(), b, true);
        if (!target) return bad(c);
        // 认证与复制分别打开文件，源身份必须贯穿两个阶段。
        auto out = create(target.value().parent.get(), target.value().name.c_str());
        if (!out) return failed(c, out.error(), MaintenanceStage::Copy);
        auto digest = safe::hashCopy(c, input.value().get(), out.value().get(), io_.get());
        auto after = safe::evidence(input.value().get());
        if (!digest || !after || !safe::same(after.value(), before) || io_->sync(out.value().get()) || io_->sync(target.value().parent.get())) {
            dest.value()->failed = true;
            return failed(c, digest ? Error{ ErrorCode::InternalError } : digest.error(), MaintenanceStage::Copy);
        }
        return BackupContent{ b, digest.value() };
    }
    /// 在写入索引前按内容绑定逐项检查本页。
    MaintenanceResult<void> appendContentIndex(const MaintenanceContext& c, const MaintenanceDestination& d,
                                               const std::vector<BackupContent>& page) override {
        if (!keys_ || page.size() > 200) return bad(c);
        std::vector<Blob> blobs;
        ContentIndexValidator validator(keys_->binding());
        for (const auto& entry : page) {
            if (!validator.append(entry)) return bad(c);
            blobs.push_back(entry.blob);
        }
        return appendIndex(c, d, blobs, &page);
    }
    /// 仅从与当前绑定一致的本地备份源读取内容页。
    MaintenanceResult<Page<BackupContent, BlobId>> contentPage(const MaintenanceContext& c, MaintenanceBackupSource& source,
                                                               PageSize size, std::optional<BlobId> after) override {
        auto* backup = dynamic_cast<Backup*>(&source);
        if (!keys_ || !backup || !matches(backup->value)) return bad(c);
        return backup->pageOfContent(c, size, after);
    }
    std::shared_ptr<safe::Io> io_;
    MaintenanceFailure bad(const MaintenanceContext& c, MaintenanceStage s = MaintenanceStage::Verify) {
        return safe::failure(c, s, c.cancelled.load() ? MaintenanceError::Cancelled : MaintenanceError::IntegrityError);
    }
    MaintenanceFailure failed(const MaintenanceContext& c, const Error& e, MaintenanceStage stage) {
        const auto code = c.cancelled.load() ? MaintenanceError::Cancelled : e.code == ErrorCode::StorageFull ? MaintenanceError::StorageFull
                                                                         : e.code == ErrorCode::InternalError ? MaintenanceError::IoError
                                                                                                              : MaintenanceError::IntegrityError;
        return safe::failure(c, stage, code, MaintenanceOutcome::Unknown);
    }

public:
    /// 从上传确认点和文件观察结果识别尾槽，不能只看后缀。
    bool validSlot(const MaintenanceContext& call, const InstanceLease& lease, UploadId id, char slot) {
        if (!keys_ || keys_->binding().format == ContentFormat::Plain) return false;
        Result<ContentCheckpoint> point = ErrorCode::IntegrityError;
        if (capture_)
            point = capture_->checkpoint(id);
        else {
            auto db = sqlite::detail::OfflineContent::open(lease.root() / ".anof", keys_->binding());
            if (!db) return false;
            point = db.value()->checkpoint(TemporaryFile{ id });
        }
        if (!point) return false;
        auto observed = inspectContent(call, lease, TemporaryFile{ id }, point.value(), InspectionMode::Quick);
        return observed && (slot == 'a' ? observed.value().slotA : observed.value().slotB).has_value();
    }
    explicit Files(const ContentProtection& keys, ContentReader* capture) : keys_(&keys), capture_(capture), io_(std::make_shared<safe::Io>()) {}
    explicit Files(std::shared_ptr<safe::Io> io = std::make_shared<safe::Io>(), const ContentProtection* keys = nullptr)
        : keys_(keys), io_(std::move(io)) {}
    /// 区分文件缺失与检查失败，完整模式额外计算摘要。
    MaintenanceResult<std::optional<MaintenanceFileObservation>> observe(const MaintenanceContext& c,
                                                                         const InstanceLease& lease,
                                                                         const MaintenanceFileKey& key,
                                                                         InspectionMode mode) override {
        if (c.cancelled.load()) return safe::failure(c, MaintenanceStage::Inspect, MaintenanceError::Cancelled);
        auto location = safe::locate(lease, key);
        if (!location) {
            if (location.error().code == ErrorCode::NotFound && std::holds_alternative<BlobId>(key)) {
                auto base = fs::instanceDirectory(lease);
                if (base && safe::directory(base.value(), "objects")) return std::optional<MaintenanceFileObservation>{};
            }
            return safe::failure(c, MaintenanceStage::Inspect, MaintenanceError::UnsafePath);
        }
        auto& loc = location.value();
        auto file = fs::openPrivateFile(loc.parent.get(), loc.name.c_str(), false);
        if (!file) {
            if (file.error().code == ErrorCode::NotFound) return std::optional<MaintenanceFileObservation>{};
            return safe::failure(c, MaintenanceStage::Inspect, MaintenanceError::UnsafePath);
        }
        auto before = safe::evidence(file.value().get());
        if (!before) return bad(c);
        std::optional<Sha256> hash;
        if (mode == InspectionMode::Full) {
            auto digest = safe::hashCopy(c, file.value().get(), -1, io_.get());
            if (!digest) return failed(c, digest.error(), MaintenanceStage::Inspect);
            hash = digest.value().sha256;
        }
        auto check = fs::openPrivateFile(loc.parent.get(), loc.name.c_str(), false);
        if (!check) return bad(c);
        auto after = safe::evidence(check.value().get());
        if (!after || !safe::same(before.value(), after.value())) return bad(c);
        return std::optional<MaintenanceFileObservation>{ { key, before.value(), hash } };
    }
    /// 恢复前核对维护动作及其已落盘效果。
    MaintenanceResult<MaintenanceActionEvidence> verifyAction(const MaintenanceContext& c, const InstanceLease& lease,
                                                              const MaintenanceEvidenceBinding& binding,
                                                              const MaintenanceAction& action) override {
        if (auto* t = std::get_if<TruncateUnconfirmedTail>(&action.payload); t && keys_) {
            if (!t->checkpoint || !t->versionDigest || t->checkpoint->seal || !contentLayout(*t->checkpoint) ||
                t->confirmed != t->checkpoint->confirmed || action.expectedPostcondition != sqlite::detail::tailPostcondition(*t)) return bad(c);
            auto checked = detail::checkContent(c, lease, *keys_, TemporaryFile{ t->id }, *t->checkpoint, InspectionMode::Full, t, &binding);
            if (!checked)
                return checked.error().code == ErrorCode::CommitOutcomeUnknown
                           ? failed(c, checked.error(), MaintenanceStage::Verify)
                           : bad(c);
        }
        auto result = verifyActionImpl(c, lease, binding, action);
        if (!result) {
            auto failure = result.error();
            failure.action = action.id;
            return failure;
        }
        return result;
    }
    /// 按动作类型复核现场，不能仅凭数据库阶段认定文件操作完成。
    MaintenanceResult<MaintenanceActionEvidence> verifyActionImpl(const MaintenanceContext& c, const InstanceLease& lease,
                                                                  const MaintenanceEvidenceBinding& binding,
                                                                  const MaintenanceAction& action) {
        std::vector<MaintenanceFileKey> keys;
        InspectionMode mode = InspectionMode::Full;
        bool synchronize = true;
        std::visit(
            [&](const auto& p) {
                using T = std::decay_t<decltype(p)>;
                if constexpr (std::is_same_v<T, RecomputeAccounting>) {
                } else if constexpr (std::is_same_v<T, QuarantineOrphan>) {
                    keys.push_back(std::visit([](const auto& id) -> MaintenanceFileKey { return id; }, p.source));
                    keys.push_back(p.destination);
                } else {
                    keys.push_back(p.id);
                    if constexpr (std::is_same_v<T, MarkBlobUnavailable>) {
                        synchronize = false;
                        if (p.evidence.reason != UnavailableReason::Hash) mode = InspectionMode::Quick;
                    }
                    if constexpr (std::is_same_v<T, TruncateUnconfirmedTail>) mode = InspectionMode::Quick;
                }
            },
            action.payload);
        if (keys.empty()) return safe::failure(c, MaintenanceStage::Verify, MaintenanceError::InvalidArgument);
        if (const auto* resume = std::get_if<ResumeUpload>(&action.payload)) {
            auto upload = sqlite::readMaintenanceUpload(lease, resume->id);
            if (!upload || upload.value().generation.value() < resume->generation.value()) return bad(c);
            if (upload.value().pendingBlobId) keys.push_back(*upload.value().pendingBlobId);
        }
        MaintenanceActionEvidence out{ binding, MaintenanceEvidenceQuality::Durable, {}, action.expectedPostcondition };
        std::optional<ContentCheckpoint> checkpoint;
        for (const auto& key : keys) {
            auto observed = observe(c, lease, key, mode);
            if (keys_ && observed && observed.value() && mode == InspectionMode::Full &&
                (std::holds_alternative<ResumeUpload>(action.payload) || std::holds_alternative<VerifyRestoredBlob>(action.payload) ||
                 (keys_->binding().format != ContentFormat::Plain && std::holds_alternative<MarkBlobUnavailable>(action.payload)))) {
                auto db = sqlite::detail::OfflineContent::open(lease.root() / ".anof", keys_->binding());
                if (!db) return bad(c);
                TransferFileKey resource = std::holds_alternative<UploadId>(key)
                                               ? TransferFileKey{ TemporaryFile{ std::get<UploadId>(key) } }
                                               : TransferFileKey{ ObjectFile{ std::get<BlobId>(key) } };
                auto p = db.value()->checkpoint(resource);
                if (!p) return bad(c);
                auto proof = detail::checkContent(c, lease, *keys_, resource, p.value(), mode);
                if (!proof || !safe::same(proof.value().main, observed.value()->evidence)) return bad(c);
                checkpoint = p.value();
            }
            if (!observed) return observed.error();
            if (synchronize) {
                auto loc = safe::locate(lease, key);
                if (!loc) return bad(c);
                if (observed.value()) {
                    auto f = fs::openPrivateFile(loc.value().parent.get(), loc.value().name.c_str(), true);
                    if (!f) return bad(c);
                    auto evidence = safe::evidence(f.value().get());
                    if (!evidence || !safe::same(evidence.value(), observed.value()->evidence)) return bad(c);
                    if (io_->sync(f.value().get())) return safe::ioFailure(c, MaintenanceStage::Verify, true);
                }
                if (io_->sync(loc.value().parent.get())) return safe::ioFailure(c, MaintenanceStage::Verify, true);
            }
            auto fresh = observe(c, lease, key, mode);
            if (!fresh || bool(fresh.value()) != bool(observed.value()) ||
                (fresh.value() && (!safe::same(fresh.value()->evidence, observed.value()->evidence) ||
                                   fresh.value()->sha256 != observed.value()->sha256)))
                return bad(c);
            if (checkpoint && observed.value()) observed.value()->sha256 = checkpoint->seal;
            out.files.push_back({ key,
                                  observed.value() ? std::optional<FileEvidence>{ observed.value()->evidence }
                                                   : std::optional<FileEvidence>{},
                                  observed.value() ? observed.value()->sha256 : std::optional<Sha256>{} });
        }
        if (!validateMaintenanceEvidence(binding, action, out)) return bad(c);
        if (const auto* resume = std::get_if<ResumeUpload>(&action.payload)) {
            auto upload = sqlite::readMaintenanceUpload(lease, resume->id);
            if (!upload ||
                !sqlite::validateMaintenanceUploadFacts(upload.value(), *resume, out, checkpoint ? &*checkpoint : nullptr))
                return bad(c);
        }
        return out;
    }
    MaintenanceResult<void> copyObject(const MaintenanceContext& c, const InstanceLease& lease,
                                       const MaintenanceDestination& d, const Blob& b,
                                       const FileEvidence& before) override {
        auto dest = safe::destination(d);
        if (!dest) return bad(c);
        if (keys_) return bad(c);
        auto src = safe::locate(lease, b.id);
        if (!src) return bad(c);
        auto in = fs::openPrivateFile(src.value().parent.get(), src.value().name.c_str(), false);
        if (!in) return bad(c);
        auto actual = safe::evidence(in.value().get());
        if (!actual || !safe::same(actual.value(), before)) return bad(c);
        auto out = objectLocation(dest.value()->stage.get(), b, true);
        if (!out) return bad(c);
        auto copied = copy(c, in.value().get(), out.value().parent.get(), out.value().name.c_str(),
                           { ByteCount::from(b.size.value()).value(), b.sha256 }, io_.get());
        if (!copied) return failed(c, copied.error(), MaintenanceStage::Copy);
        return {};
    }
    /// 核对隔离意图和源目标状态后移动，保留重入时区分两端的证据。
    MaintenanceResult<FileEvidence> quarantine(const MaintenanceContext& c, const InstanceLease& lease, const QuarantineEntry& q) override {
        if (!validateQuarantineEntry(q) || q.state != QuarantineState::Prepared) return bad(c);
        if (keys_) {
            if (capture_ || !fs::validateInstanceLease(lease)) return bad(c);
            auto db = sqlite::detail::OfflineContent::open(lease.root() / ".anof", keys_->binding());
            if (!db || !db.value()->quarantineIntent(q)) return bad(c);
        }
        auto key = std::visit([](const auto& id) -> MaintenanceFileKey { return id; }, q.source);
        auto source = observe(c, lease, key, InspectionMode::Full);
        auto target = observe(c, lease, q.id, InspectionMode::Full);
        if (!source) return source.error();
        if (!target) return target.error();
        auto src = safe::locate(lease, key), dst = safe::locate(lease, q.id);
        if (!src || !dst) return bad(c);
        if (source.value() && target.value()) return bad(c);
        if (!source.value() && !target.value()) return bad(c);
        if (source.value()) {
            if (!safe::same(source.value()->evidence, q.evidence) || source.value()->sha256 != q.sha256) return bad(c);
            if (io_->rename(src.value().parent.get(), src.value().name.c_str(), dst.value().parent.get(),
                            dst.value().name.c_str()))
                return safe::ioFailure(c, MaintenanceStage::Recover);
        } else if (target.value()->sha256 != q.sha256 || target.value()->evidence.device != q.evidence.device ||
                   target.value()->evidence.inode != q.evidence.inode || target.value()->evidence.size != q.evidence.size)
            return bad(c);
        if (io_->sync(src.value().parent.get()) || io_->sync(dst.value().parent.get()))
            return safe::ioFailure(c, MaintenanceStage::Recover, true);
        auto final = observe(c, lease, q.id, InspectionMode::Full);
        if (!final || !final.value())
            return safe::failure(c, MaintenanceStage::Recover, MaintenanceError::PublicationOutcomeUnknown,
                                 MaintenanceOutcome::Unknown);
        return final.value()->evidence;
    }
    /// 以持久确认点限制截断范围，捕获副本不能授权修复。
    MaintenanceResult<void> truncateTail(const MaintenanceContext& c, const InstanceLease& lease, const TruncateUnconfirmedTail& p) override {
        if (keys_) {
            if (capture_ || !p.checkpoint) return bad(c);
            auto result = detail::checkContent(c, lease, *keys_, TemporaryFile{ p.id }, *p.checkpoint, InspectionMode::Full, &p);
            if (!result)
                return result.error().code == ErrorCode::CommitOutcomeUnknown
                           ? failed(c, result.error(), MaintenanceStage::Recover)
                           : bad(c);
            return {};
        }
        if (p.checkpoint || p.versionDigest || p.slotA || p.slotB) return bad(c);
        auto loc = safe::locate(lease, p.id);
        if (!loc) return bad(c);
        auto fd = fs::openPrivateFile(loc.value().parent.get(), loc.value().name.c_str(), true);
        if (!fd) return bad(c);
        auto before = safe::evidence(fd.value().get());
        if (!before || !safe::same(before.value(), p.before) || p.confirmed.value() > before.value().size.value()) return bad(c);
        if (c.cancelled.load()) return safe::failure(c, MaintenanceStage::Recover, MaintenanceError::Cancelled);
        if (io_->truncate(fd.value().get(), p.confirmed.value())) return safe::ioFailure(c, MaintenanceStage::Recover, true);
        if (io_->sync(fd.value().get())) return safe::ioFailure(c, MaintenanceStage::Recover, true);
        return {};
    }
    /// 把通过校验的配置写入恢复暂存目录。
    MaintenanceResult<BackupFileDigest> writeConfiguration(const MaintenanceContext& c, const MaintenanceDestination& d,
                                                           const InstanceConfiguration& value) override {
        auto dest = safe::destination(d);
        if (!dest) return bad(c);
        if (!validConfiguration(value, d)) return bad(c);
        auto text = config::detail::serializeConfiguration(value);
        if (!text) return bad(c);
        auto saved = textFile(dest.value()->stage.get(), "config.toml", text.value(), io_.get());
        if (!saved) return failed(c, saved.error(), MaintenanceStage::Copy);
        auto file = fs::openPrivateFile(dest.value()->stage.get(), "config.toml", false);
        if (!file) return bad(c);
        auto hash = safe::hashCopy(c, file.value().get(), -1, io_.get());
        if (!hash) return bad(c);
        return hash.value();
    }
    MaintenanceResult<void> appendObjectIndex(const MaintenanceContext& c, const MaintenanceDestination& d,
                                              const std::vector<Blob>& page) override {
        if (keys_ && !page.empty()) return bad(c);
        return appendIndex(c, d, page, nullptr);
    }
    /// 向暂存目标追加一页索引，跨页累计顺序、数量与字节数。失败的目标不能封存。
    MaintenanceResult<void> appendIndex(const MaintenanceContext& c, const MaintenanceDestination& d,
                                        const std::vector<Blob>& page, const std::vector<BackupContent>* entries) {
        if (c.cancelled.load()) return bad(c);
        std::size_t i = 0;
        auto dest = safe::destination(d);
        if (!dest || page.size() > 200 || dest.value()->finishedIndex || dest.value()->failed) return bad(c);
        auto next = dest.value()->index;
        auto count = dest.value()->indexCount;
        auto bytes = dest.value()->indexBytes;
        std::string text;
        for (const auto& b : page) {
            if (!next.append(b)) return bad(c);
            text += (entries ? codec::encode(entries->at(i++)) : codec::encode(b)).dump() + "\n";
            count = count.add(1).value();
            auto sum = bytes.add(b.size.value());
            if (!sum) return bad(c);
            bytes = sum.value();
        }
        OwnedFd fd(::openat(dest.value()->stage.get(), "objects.jsonl", O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC | O_NOFOLLOW, 0600));
        if (fd.get() < 0) {
            if (errno != EEXIST) return safe::ioFailure(c, MaintenanceStage::Copy);
            auto old = fs::openPrivateFile(dest.value()->stage.get(), "objects.jsonl", true);
            if (!old) return bad(c);
            fd = std::move(old).value();
            if (::lseek(fd.get(), 0, SEEK_END) < 0) return bad(c);
        }
        auto written = safe::writeAll(fd.get(), text.data(), text.size(), io_.get());
        if (!written) {
            dest.value()->failed = true;
            return safe::ioFailure(c, MaintenanceStage::Copy, true);
        }
        dest.value()->index = next;
        dest.value()->indexCount = count;
        dest.value()->indexBytes = bytes;
        return {};
    }
    /// 核对累计结果并结束索引写入，禁止继续追加。
    MaintenanceResult<BackupObjectIndex> finishObjectIndex(const MaintenanceContext& c, const MaintenanceDestination& d) override {
        auto dest = safe::destination(d);
        if (!dest || dest.value()->failed) return bad(c);
        if (dest.value()->finishedIndex) return *dest.value()->finishedIndex;
        auto empty = appendObjectIndex(c, d, {});
        if (!empty) return empty.error();
        auto fd = fs::openPrivateFile(dest.value()->stage.get(), "objects.jsonl", true);
        if (!fd) return bad(c);
        if (io_->sync(fd.value().get())) return safe::ioFailure(c, MaintenanceStage::Copy, true);
        auto hash = safe::hashCopy(c, fd.value().get(), -1, io_.get());
        if (!hash) return bad(c);
        BackupObjectIndex out{ hash.value(), dest.value()->indexCount, dest.value()->indexBytes };
        dest.value()->finishedIndex = out;
        return out;
    }
    /// 核验清单及索引后返回持有备份目录的读取对象。
    MaintenanceResult<std::unique_ptr<MaintenanceBackupSource>> openBackup(const MaintenanceContext&, const std::filesystem::path&) override;
    /// 封存暂存目录中的备份清单，目标名尚未发布。
    MaintenanceResult<void> sealBackup(const MaintenanceContext&, const MaintenanceDestination&, const BackupManifest&) override;
    /// 复制已验证的备份到恢复暂存目录并保存清单证据。
    MaintenanceResult<void> copyBackup(const MaintenanceContext&, MaintenanceBackupSource&, const MaintenanceDestination&) override;
    /// 在发布前核对恢复实例的数据库、对象集合与目录同步。
    MaintenanceResult<void> sealRestoredInstance(const MaintenanceContext&, const MaintenanceDestination&, InstanceId) override;
    /// 只发布已封存的目录，改名后父目录同步失败须保留目标路径。
    MaintenanceResult<void> publish(const MaintenanceContext&, const MaintenanceDestination&) override;
    /// 按原始指纹核对另存副本，不将其作为规范化备份。
    MaintenanceResult<void> verifyOriginal(const MaintenanceContext&, const std::filesystem::path&, const MaintenanceFingerprint&) override;
    /// 保留修复前的原始文件和指纹供事后核对。
    MaintenanceResult<void> preserveOriginal(const MaintenanceContext&, const InstanceLease&, const MaintenanceDestination&,
                                             const MaintenanceFingerprint&) override;
    /// 创建借用实例锁的分批文件枚举器。读取中途失败后须重新开始。
    MaintenanceResult<std::unique_ptr<MaintenanceInventory>> inventory(const MaintenanceContext&, const InstanceLease&, InspectionMode) override;
};
MaintenanceResult<std::unique_ptr<MaintenanceBackupSource>> Files::openBackup(const MaintenanceContext& c, const std::filesystem::path& path) {
    auto valid = validateMaintenanceCall(c, c.operationId, MaintenanceStage::Verify);
    if (!valid) return valid.error();
    auto root = fs::openInstanceRoot(path);
    if (!root) return safe::failure(c, MaintenanceStage::Verify, MaintenanceError::UnsafePath);
    auto read = [&](const char* name, std::size_t limit) -> Result<std::string> {
        auto fd = fs::openPrivateFile(root.value().rootFd.get(), name, false);
        if (!fd) return fd.error();
        return fs::readBoundedFile(fd.value().get(), limit, ErrorCode::IntegrityError);
    };
    auto text = read("manifest.json", kBackupManifestBytes), complete = read("COMPLETE", 65);
    if (!text || !complete) return bad(c);
    auto json = codec::parseStrict(text.value(), kBackupManifestBytes);
    if (!json) return bad(c);
    auto manifest = codec::manifest(json.value());
    if (!manifest || !matches(manifest.value())) return bad(c);
    std::array<unsigned char, 32> hash{};
    crypto_hash_sha256(hash.data(), reinterpret_cast<const unsigned char*>(text.value().data()), text.value().size());
    if (complete.value() != Sha256(hash).toString() + "\n") return bad(c);
    for (auto pair : { std::pair<const char*, BackupFileDigest>{ "metadata.sqlite3", manifest.value().database },
                       { "config.toml", manifest.value().configuration },
                       { "objects.jsonl", manifest.value().objects.file } }) {
        auto file = fs::openPrivateFile(root.value().rootFd.get(), pair.first, false);
        if (!file) return bad(c);
        auto digest = safe::hashCopy(c, file.value().get(), -1, io_.get());
        if (!digest || digest.value().size != pair.second.size || digest.value().sha256 != pair.second.sha256) return bad(c);
    }
    if (keys_) {
        auto configText = read("config.toml", 65536);
        if (!configText) return bad(c);
        auto cfg = config::detail::parseConfiguration(configText.value(), true, true);
        if (!cfg || cfg.value().content.format != keys_->binding().format) return bad(c);
    }
    auto objectsDirectory = safe::directory(root.value().rootFd.get(), "objects");
    if (!objectsDirectory) return bad(c);
    auto index = fs::openPrivateFile(root.value().rootFd.get(), "objects.jsonl", false);
    if (!index) return bad(c);
    Lines lines{ index.value().get() };
    const auto& manifestValue = manifest.value();
    const auto& folder = path;
    constexpr bool restored = false;
    if (!matches(manifestValue)) return bad(c);
    BackupIndexValidator validator;
    ContentIndexValidator contentIndex(manifestValue.content);
    std::unique_ptr<sqlite::detail::OfflineContent> rows;
    if (keys_) {
        auto opened = sqlite::detail::OfflineContent::open(folder, keys_->binding(), &manifestValue, restored);
        if (!opened) return bad(c);
        rows = std::move(opened).value();
    }
    std::size_t expected = 0;
    for (;;) {
        auto line = lines.next();
        if (!line) return bad(c);
        if (!line.value()) break;
        auto parsed = codec::parseStrict(*line.value(), kBackupObjectLineBytes);
        if (!parsed) return bad(c);
        auto entry = codec::entry(parsed.value(), manifestValue);
        if (!entry || (keys_ && !contentIndex.append(entry.value()))) return bad(c);
        Result<Blob> blob = entry.value().blob;
        if (!blob || !validator.append(blob.value())) return bad(c);
        auto loc = objectLocation(root.value().rootFd.get(), blob.value(), false);
        if (!loc) return bad(c);
        auto file = fs::openPrivateFile(loc.value().parent.get(), loc.value().name.c_str(), false);
        if (!file) return bad(c);
        auto digest = safe::hashCopy(c, file.value().get(), -1, io_.get());
        if (!digest || digest.value().size != entry.value().stored.size || digest.value().sha256 != entry.value().stored.sha256) return bad(c);
        if (keys_ && !detail::verifyStoredContent(c, file.value().get(), entry.value(), *keys_, *rows)) return bad(c);
        ++expected;
    }
    rows.reset();
    if (keys_ && !system::maintenance::checkManifest(manifestValue, &contentIndex)) return bad(c);
    if (!validator.finish(manifest.value().objects)) return bad(c);
    auto actual = scanFiles(root.value().rootFd.get(), { "metadata.sqlite3", "config.toml", "manifest.json", "objects.jsonl", "COMPLETE" });
    if (!actual || actual.value() != expected) return bad(c);
    return std::unique_ptr<MaintenanceBackupSource>(new Backup(c, path, std::move(root.value().rootFd), manifest.value(), io_));
}
MaintenanceResult<void> Files::sealBackup(const MaintenanceContext& c, const MaintenanceDestination& d, const BackupManifest& manifest) {
    auto dest = safe::destination(d);
    if (!dest || !matches(manifest) || dest.value()->sealed) return bad(c);
    auto index = finishObjectIndex(c, d);
    if (!index) return index.error();
    if (index.value().file.sha256 != manifest.objects.file.sha256 ||
        index.value().file.size != manifest.objects.file.size || index.value().count != manifest.objects.count ||
        index.value().totalBytes != manifest.objects.totalBytes)
        return bad(c);
    auto objects = safe::directory(dest.value()->stage.get(), "objects", true);
    if (!objects) return bad(c);
    auto text = codec::encode(manifest).dump() + "\n";
    if (text.size() > kBackupManifestBytes) return bad(c);
    auto written = textFile(dest.value()->stage.get(), "manifest.json", text, io_.get());
    if (!written) return bad(c);
    std::array<unsigned char, 32> hash{};
    crypto_hash_sha256(hash.data(), reinterpret_cast<const unsigned char*>(text.data()), text.size());
    written = textFile(dest.value()->stage.get(), "COMPLETE", Sha256(hash).toString() + "\n", io_.get());
    if (!written) return bad(c);
    auto checked = openBackup(c, d.staging());
    if (!checked) return checked.error();
    if (io_->sync(objects.value().get()) || io_->sync(dest.value()->stage.get())) return safe::ioFailure(c, MaintenanceStage::Verify, true);
    dest.value()->sealed = true;
    return {};
}
MaintenanceResult<void> Files::copyBackup(const MaintenanceContext& c, MaintenanceBackupSource& source, const MaintenanceDestination& d) {
    auto* backup = dynamic_cast<Backup*>(&source);
    auto dest = safe::destination(d);
    if (!backup || !dest || !matches(backup->value)) return bad(c);
    auto valid = validateMaintenanceCall(c, backup->operation, MaintenanceStage::Verify);
    if (!valid) return valid.error();
    auto db = fs::openPrivateFile(backup->root.get(), "metadata.sqlite3", false);
    if (!db) return bad(c);
    auto work = [&]() -> MaintenanceResult<void> {
        auto copied = copy(c, db.value().get(), dest.value()->stage.get(), "metadata.sqlite3", backup->value.database, io_.get());
        if (!copied) return failed(c, copied.error(), MaintenanceStage::Copy);
        std::optional<BlobId> after;
        do {
            auto page = backup->pageOfContent(c, PageSize::from(200).value(), after);
            if (!page) return page.error();
            for (const auto& entry : page.value().items) {
                const auto& b = entry.blob;
                auto from = objectLocation(backup->root.get(), b, false), to = objectLocation(dest.value()->stage.get(), b, true);
                if (!from || !to) return bad(c);
                auto input = fs::openPrivateFile(from.value().parent.get(), from.value().name.c_str(), false);
                if (!input) return bad(c);
                auto r = copy(c, input.value().get(), to.value().parent.get(), to.value().name.c_str(), entry.stored, io_.get());
                if (!r) return failed(c, r.error(), MaintenanceStage::Copy);
            }
            after = page.value().next;
        } while (after);
        auto index = fs::openPrivateFile(backup->root.get(), "objects.jsonl", false);
        if (!index) return bad(c);
        auto copiedIndex = copy(c, index.value().get(), dest.value()->stage.get(), "objects.jsonl", backup->value.objects.file, io_.get());
        if (!copiedIndex) return failed(c, copiedIndex.error(), MaintenanceStage::Copy);
        dest.value()->restoreManifest = backup->value;
        return {};
    };
    auto result = work();
    if (!result) {
        auto error = result.error();
        error.outcome = MaintenanceOutcome::Unknown;
        dest.value()->failed = true;
        return error;
    }
    return {};
}
MaintenanceResult<void> Files::sealRestoredInstance(const MaintenanceContext& c, const MaintenanceDestination& d, InstanceId id) {
    auto dest = safe::destination(d);
    if (!dest || dest.value()->sealed || dest.value()->failed || !dest.value()->restorePrepared ||
        *dest.value()->restorePrepared != id || !dest.value()->restoreManifest ||
        dest.value()->restoreManifest->instance != id)
        return bad(c);
    auto index = fs::openPrivateFile(dest.value()->stage.get(), "objects.jsonl", false);
    if (!index) return bad(c);
    auto indexHash = safe::hashCopy(c, index.value().get(), -1, io_.get());
    const auto& expected = dest.value()->restoreManifest->objects;
    if (!indexHash || indexHash.value().size != expected.file.size || indexHash.value().sha256 != expected.file.sha256 ||
        ::lseek(index.value().get(), 0, SEEK_SET) < 0)
        return bad(c);
    Lines lines{ index.value().get() };
    const auto& manifestValue = *dest.value()->restoreManifest;
    const auto& folder = d.staging();
    constexpr bool restored = true;
    if (!matches(manifestValue)) return bad(c);
    BackupIndexValidator validator;
    ContentIndexValidator contentIndex(manifestValue.content);
    std::unique_ptr<sqlite::detail::OfflineContent> rows;
    if (keys_) {
        auto opened = sqlite::detail::OfflineContent::open(folder, keys_->binding(), &manifestValue, restored);
        if (!opened) return bad(c);
        rows = std::move(opened).value();
    }
    for (;;) {
        auto line = lines.next();
        if (!line) return bad(c);
        if (!line.value()) break;
        auto json = codec::parseStrict(*line.value(), kBackupObjectLineBytes);
        if (!json) return bad(c);
        auto entry = codec::entry(json.value(), manifestValue);
        if (!entry || (keys_ && !contentIndex.append(entry.value()))) return bad(c);
        Result<Blob> blob = entry.value().blob;
        if (!blob || !validator.append(blob.value())) return bad(c);
        auto loc = objectLocation(dest.value()->stage.get(), blob.value(), false);
        if (!loc) return bad(c);
        auto file = fs::openPrivateFile(loc.value().parent.get(), loc.value().name.c_str(), false);
        if (!file) return bad(c);
        auto hash = safe::hashCopy(c, file.value().get(), -1, io_.get());
        if (!hash || hash.value().sha256 != entry.value().stored.sha256 || hash.value().size != entry.value().stored.size) return bad(c);
        if (keys_ && !detail::verifyStoredContent(c, file.value().get(), entry.value(), *keys_, *rows)) return bad(c);
        if (io_->sync(file.value().get()) || io_->sync(loc.value().parent.get())) return safe::ioFailure(c, MaintenanceStage::Verify, true);
    }
    rows.reset();
    if (keys_ && !system::maintenance::checkManifest(manifestValue, &contentIndex)) return bad(c);
    if (!validator.finish(expected)) return bad(c);
    auto key = fs::loadInviteKey(dest.value()->stage.get(), id);
    if (!key || !dest.value()->restoreKey || key.value()->keyId().bytes != dest.value()->restoreKey->bytes) return bad(c);
    // 暂存目录仍可能发生变化。封存前重新读取密钥，确认它与恢复事务建立的绑定一致。
    auto share = fs::loadShareKey(dest.value()->stage.get(), id);
    if (!share || !dest.value()->restoreShareKey || share.value()->keyId().bytes != dest.value()->restoreShareKey->bytes) return bad(c);
    auto count = scanFiles(dest.value()->stage.get(), { "metadata.sqlite3", "config.toml", "objects.jsonl", "invite.key", "share.key" });
    if (!count || count.value() != static_cast<std::size_t>(expected.count.value())) return bad(c);
    auto config = fs::openPrivateFile(dest.value()->stage.get(), "config.toml", false);
    if (!config) return bad(c);
    auto text = fs::readBoundedFile(config.value().get(), 65536, ErrorCode::IntegrityError);
    if (!text) return bad(c);
    auto configuration = config::detail::parseConfiguration(text.value(), true, keys_ != nullptr);
    if (!configuration || !validConfiguration(configuration.value(), d)) return bad(c);
    auto metadata = fs::openPrivateFile(dest.value()->stage.get(), "metadata.sqlite3", false);
    if (!metadata) return bad(c);
    if (io_->sync(metadata.value().get()) || io_->sync(config.value().get())) return safe::ioFailure(c, MaintenanceStage::Verify, true);
    if (::unlinkat(dest.value()->stage.get(), "objects.jsonl", 0)) return safe::ioFailure(c, MaintenanceStage::Verify, true);
    auto anof = safe::directory(dest.value()->stage.get(), ".anof", true);
    if (!anof) return bad(c);
    auto objects = safe::directory(dest.value()->stage.get(), "objects", true);
    if (!objects) return bad(c);
    // shard 的目录项属于 objects；必须先同步这一层，再同步其父目录。
    if (io_->sync(objects.value().get())) return safe::ioFailure(c, MaintenanceStage::Verify, true);
    // 此处只整理暂存目录的内部布局，最终名称必须等所有目录层级同步并封存后才能发布。
    for (auto name : { "metadata.sqlite3", "config.toml", "objects", "invite.key", "share.key" })
        if (io_->rename(dest.value()->stage.get(), name, anof.value().get(), name)) return safe::ioFailure(c, MaintenanceStage::Verify, true);
    for (auto name : { "uploads", "quarantine" }) {
        auto sub = safe::directory(anof.value().get(), name, true);
        if (!sub || io_->sync(sub.value().get())) return safe::ioFailure(c, MaintenanceStage::Verify, true);
    }
    for (auto pair : { std::pair<const char*, std::string>{ "instance.json",
                                                            fs::formatText({ id, c.operationId, manifestValue.content }) },
                       { "restore-operation", c.operationId.toString() + "\n" },
                       { "instance.lock", "" } }) {
        auto r = textFile(anof.value().get(), pair.first, pair.second, io_.get());
        if (!r) return bad(c);
    }
    if (keys_) {
        auto locks = system::makeLinuxInstanceLockProvider();
        if (!locks || !dest.value()->restoreLimits) return bad(c);
        auto lease = locks.value()->acquire(d.staging());
        if (!lease || !sqlite::openSqliteContentStore(*lease.value(), *keys_, { *dest.value()->restoreLimits, {} })) return bad(c);
    }
    if (io_->sync(anof.value().get()) || io_->sync(dest.value()->stage.get())) return safe::ioFailure(c, MaintenanceStage::Verify, true);
    dest.value()->sealed = true;
    return {};
}
MaintenanceResult<void> Files::publish(const MaintenanceContext& c, const MaintenanceDestination& d) {
    auto dest = safe::destination(d);
    if (!dest || !dest.value()->sealed) return bad(c, MaintenanceStage::Publish);
    if (c.cancelled.load()) return safe::failure(c, MaintenanceStage::Publish, MaintenanceError::Cancelled);
    if (io_->rename(dest.value()->parent.get(), d.staging().filename().c_str(), dest.value()->parent.get(), d.target().filename().c_str())) {
        if (errno == EEXIST) return safe::failure(c, MaintenanceStage::Publish, MaintenanceError::AlreadyExists);
        return safe::ioFailure(c, MaintenanceStage::Publish);
    }
    // 改名成功后最终目录已可见，同步失败只能报告效果未知。
    if (io_->sync(dest.value()->parent.get())) {
        auto failure = safe::ioFailure(c, MaintenanceStage::Publish, true);
        failure.artifact = d.target();
        return failure;
    }
    return {};
}
MaintenanceResult<void> Files::preserveOriginal(const MaintenanceContext& c, const InstanceLease& lease,
                                                const MaintenanceDestination& d,
                                                const MaintenanceFingerprint& fingerprint) {
    auto dest = safe::destination(d);
    if (!dest) return bad(c);
    if (!keys_) return bad(c, MaintenanceStage::PreserveOriginal);
    auto access = system::makeLinuxOfflineInstanceAccess(*keys_);
    if (!access) return bad(c);
    auto capture = access.value()->captureInspection(c, lease, d.staging());
    if (!capture) return capture.error();
    if (!fs::capturedProtection(*capture.value())) return bad(c, MaintenanceStage::PreserveOriginal);
    if (capture.value()->fingerprint().metadata != fingerprint.metadata ||
        capture.value()->fingerprint().inventory != fingerprint.inventory)
        return safe::failure(c, MaintenanceStage::PreserveOriginal, MaintenanceError::StalePlan);
    auto input = fs::openInstanceRoot(capture.value()->root());
    if (!input) return bad(c);
    codec::Json manifest = codec::Json::object();
    for (auto name : { "metadata.sqlite3", "metadata.sqlite3-wal", "metadata.sqlite3-journal", "metadata.sqlite3-shm.raw",
                       "config.toml", "instance.json" }) {
        auto file = fs::openPrivateFile(input.value().rootFd.get(), name, false);
        if (!file) {
            if (file.error().code == ErrorCode::NotFound) continue;
            return bad(c);
        }
        auto hash = safe::hashCopy(c, file.value().get(), -1, io_.get());
        if (!hash) return bad(c);
        auto saved =
            copy(c, file.value().get(), dest.value()->stage.get(),
                 std::string(name) == "metadata.sqlite3-shm.raw" ? "metadata.sqlite3-shm" : name, hash.value(), io_.get());
        if (!saved) return failed(c, saved.error(), MaintenanceStage::Copy);
        manifest[std::string(name) == "metadata.sqlite3-shm.raw" ? "metadata.sqlite3-shm" : name] = {
            { "size", std::to_string(hash.value().size.value()) },
            { "sha256", hash.value().sha256.toString() }
        };
    }
    capture.value().reset();
    auto text = codec::Json{
        { "format", 1 },
        { "metadata", fingerprint.metadata.toString() },
        { "inventory", fingerprint.inventory.toString() },
        { "files", manifest }
    }.dump() + "\n";
    auto saved = textFile(dest.value()->stage.get(), "raw-manifest.json", text, io_.get());
    if (!saved) return failed(c, saved.error(), MaintenanceStage::Copy);
    std::array<unsigned char, 32> hash{};
    crypto_hash_sha256(hash.data(), reinterpret_cast<const unsigned char*>(text.data()), text.size());
    saved = textFile(dest.value()->stage.get(), "COMPLETE", Sha256(hash).toString() + "\n", io_.get());
    if (!saved || io_->sync(dest.value()->stage.get())) return safe::ioFailure(c, MaintenanceStage::PreserveOriginal, true);
    dest.value()->sealed = true;
    return publish(c, d);
}
MaintenanceResult<void> Files::verifyOriginal(const MaintenanceContext& c, const std::filesystem::path& path,
                                              const MaintenanceFingerprint& expected) {
    if (c.cancelled.load()) return safe::failure(c, MaintenanceStage::PreserveOriginal, MaintenanceError::Cancelled);
    auto root = fs::openInstanceRoot(path);
    if (!root) return bad(c, MaintenanceStage::PreserveOriginal);
    auto manifestFile = fs::openPrivateFile(root.value().rootFd.get(), "raw-manifest.json", false);
    auto completeFile = fs::openPrivateFile(root.value().rootFd.get(), "COMPLETE", false);
    if (!manifestFile || !completeFile) return bad(c, MaintenanceStage::PreserveOriginal);
    auto text = fs::readBoundedFile(manifestFile.value().get(), 16384, ErrorCode::IntegrityError);
    auto marker = fs::readBoundedFile(completeFile.value().get(), 65, ErrorCode::IntegrityError);
    if (!text || !marker) return bad(c, MaintenanceStage::PreserveOriginal);
    std::array<unsigned char, 32> sum{};
    crypto_hash_sha256(sum.data(), reinterpret_cast<const unsigned char*>(text.value().data()), text.value().size());
    if (marker.value() != Sha256(sum).toString() + "\n") return bad(c, MaintenanceStage::PreserveOriginal);
    auto decoded = codec::parseStrict(text.value(), 16384);
    if (!decoded) return bad(c, MaintenanceStage::PreserveOriginal);
    try {
        auto& doc = decoded.value();
        // 原始保全目录有独立的证据格式，不能拿产品备份的清单版本解释。
        if (!doc.is_object() || doc.size() != 4 || doc.at("format") != 1 ||
            doc.at("metadata") != expected.metadata.toString() || doc.at("inventory") != expected.inventory.toString() ||
            !doc.at("files").is_object())
            return bad(c, MaintenanceStage::PreserveOriginal);
        const auto& entries = doc.at("files");
        std::set<std::string> allowed = { "raw-manifest.json", "COMPLETE" };
        crypto_hash_sha256_state fingerprint;
        crypto_hash_sha256_init(&fingerprint);
        for (const char* name : { "metadata.sqlite3", "metadata.sqlite3-wal", "metadata.sqlite3-journal",
                                  "metadata.sqlite3-shm", "config.toml", "instance.json" }) {
            std::string record;
            if (!entries.contains(name)) {
                if (std::string(name).find("sqlite3-") == std::string::npos) return bad(c, MaintenanceStage::PreserveOriginal);
                record = std::string(name) + ":absent\n";
            } else {
                const auto& entry = entries.at(name);
                if (!entry.is_object() || entry.size() != 2 || !entry.at("size").is_string() ||
                    !entry.at("sha256").is_string())
                    return bad(c, MaintenanceStage::PreserveOriginal);
                auto size = parseTransferDecimal(entry.at("size").get<std::string>());
                auto sha = Sha256::parse(entry.at("sha256").get<std::string>());
                auto file = fs::openPrivateFile(root.value().rootFd.get(), name, false);
                if (!size || !sha || !file) return bad(c, MaintenanceStage::PreserveOriginal);
                auto actual = safe::hashCopy(c, file.value().get(), -1, io_.get());
                if (!actual) return failed(c, actual.error(), MaintenanceStage::PreserveOriginal);
                if (actual.value().size != size.value() || actual.value().sha256 != sha.value())
                    return bad(c, MaintenanceStage::PreserveOriginal);
                allowed.insert(name);
                record = std::string(name) + ":" + std::to_string(size.value().value()) + ":" + sha.value().toString() + "\n";
            }
            crypto_hash_sha256_update(&fingerprint, reinterpret_cast<const unsigned char*>(record.data()), record.size());
        }
        if (entries.size() + 2 != allowed.size()) return bad(c, MaintenanceStage::PreserveOriginal);
        OwnedFd scanFd(::openat(root.value().rootFd.get(), ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
        if (scanFd.get() < 0) return bad(c, MaintenanceStage::PreserveOriginal);
        std::unique_ptr<DIR, DirCloser> directory(fs::openDirectoryStream(scanFd.get()));
        if (!directory) return bad(c, MaintenanceStage::PreserveOriginal);
        std::size_t count = 0;
        for (;;) {
            errno = 0;
            auto* entry = ::readdir(directory.get());
            if (!entry) {
                if (errno) return bad(c, MaintenanceStage::PreserveOriginal);
                break;
            }
            std::string name = entry->d_name;
            if (name == "." || name == "..") continue;
            if (!allowed.count(name) || ++count > allowed.size()) return bad(c, MaintenanceStage::PreserveOriginal);
        }
        if (count != allowed.size()) return bad(c, MaintenanceStage::PreserveOriginal);
        crypto_hash_sha256_final(&fingerprint, sum.data());
        if (Sha256(sum) != expected.metadata) return bad(c, MaintenanceStage::PreserveOriginal);
        return {};
    } catch (const std::exception&) {
        return bad(c, MaintenanceStage::PreserveOriginal);
    }
}
/// 分页枚举实例的对象、上传和隔离目录。跨页保存目录流和分片位置，租约必须持续有效。
/// 开始扫描后若未能交付本页，游标失效。调用方须重新打开枚举器，避免漏掉已读条目。
class Inventory final : public MaintenanceInventory {
    OperationId operation_;
    bool invalidated_ = false;
    const InstanceLease& lease_;
    InspectionMode mode_;
    Files files_;
    const ContentProtection* keys_;
    int area_ = 0;
    OwnedFd areaFd_, prefixFd_;
    std::unique_ptr<DIR, DirCloser> entries_, prefixes_;
    std::string prefix_;
    MaintenanceFinding unsafe() { return { FindingCode::UnsafeEntry, FindingSeverity::Error, MaintenanceResource::Instance, {}, {}, false }; }
    /// 为指定区域打开受控目录，切换区域时重新开始枚举。
    Result<void> openArea() {
        const char* names[] = { "objects", "uploads", "quarantine" };
        auto base = fs::instanceDirectory(lease_);
        if (!base) return base.error();
        auto dir = safe::directory(base.value(), names[area_]);
        if (!dir) return dir.error();
        areaFd_ = std::move(dir).value();
        auto* stream = fs::openDirectoryStream(areaFd_.get());
        if (!stream) return ErrorCode::InternalError;
        if (area_ == 0)
            prefixes_.reset(stream);
        else
            entries_.reset(stream);
        return {};
    }

public:
    Inventory(const MaintenanceContext& c, const InstanceLease& lease, InspectionMode mode, const Files& files,
              const ContentProtection* keys)
        : operation_(c.operationId), lease_(lease), mode_(mode), files_(files), keys_(keys) {}
    MaintenanceResult<std::vector<InventoryItem>> next(const MaintenanceContext& call, PageSize size) override {
        auto valid = validateMaintenanceCall(call, operation_, MaintenanceStage::Inspect);
        if (!valid) return valid.error();
        if (invalidated_) return safe::failure(call, MaintenanceStage::Inspect, MaintenanceError::InvalidArgument);
        // 入口拒绝不改变游标；开始扫描后任何异常退出要求重开，不能跳过已消费项。
        invalidated_ = true;
        std::vector<InventoryItem> page;
        if (!fs::validateInstanceLease(lease_)) return safe::failure(call, MaintenanceStage::Inspect, MaintenanceError::UnsafePath);
        while (page.size() < static_cast<std::size_t>(size.value()) && area_ < 3) {
            if (call.cancelled.load()) return safe::failure(call, MaintenanceStage::Inspect, MaintenanceError::Cancelled);
            if (!entries_ && !prefixes_) {
                auto r = openArea();
                if (!r) {
                    page.push_back(unsafe());
                    ++area_;
                    continue;
                }
            }
            if (area_ == 0 && !entries_) {
                errno = 0;
                auto* e = ::readdir(prefixes_.get());
                if (!e) {
                    if (errno) return safe::ioFailure(call, MaintenanceStage::Inspect);
                    prefixes_.reset();
                    ++area_;
                    continue;
                }
                prefix_ = e->d_name;
                if (prefix_ == "." || prefix_ == "..") continue;
                if (prefix_.size() != 2 || prefix_.find_first_not_of("0123456789abcdef") != std::string::npos) {
                    page.push_back(unsafe());
                    continue;
                }
                auto sub = safe::directory(areaFd_.get(), prefix_);
                if (!sub) {
                    page.push_back(unsafe());
                    continue;
                }
                prefixFd_ = std::move(sub).value();
                auto* stream = fs::openDirectoryStream(prefixFd_.get());
                if (!stream) return safe::ioFailure(call, MaintenanceStage::Inspect);
                entries_.reset(stream);
            }
            errno = 0;
            auto* e = ::readdir(entries_.get());
            if (!e) {
                if (errno) return safe::ioFailure(call, MaintenanceStage::Inspect);
                entries_.reset();
                if (area_ != 0) ++area_;
                continue;
            }
            std::string name = e->d_name;
            if (name == "." || name == "..") continue;
            std::optional<MaintenanceFileKey> key;
            if (area_ == 0) {
                auto id = BlobId::parse(name);
                if (id && name.substr(0, 2) == prefix_) key = id.value();
            } else if (area_ == 1) {
                if (keys_ && name.size() == 43 && (name.substr(36) == ".part.a" || name.substr(36) == ".part.b")) {
                    auto upload = UploadId::parse(name.substr(0, 36));
                    if (upload && upload.value().toString() == name.substr(0, 36) &&
                        files_.validSlot(call, lease_, upload.value(), name.back()))
                        continue;
                }
                if (name.size() == 41 && name.substr(36) == ".part") {
                    auto id = UploadId::parse(name.substr(0, 36));
                    if (id) key = id.value();
                }
            } else {
                auto id = QuarantineId::parse(name);
                if (id) key = id.value();
            }
            if (!key) {
                page.push_back(unsafe());
                continue;
            }
            auto observed = files_.observe(call, lease_, *key, mode_);
            if (!observed && observed.error().code == MaintenanceError::Cancelled) return observed.error();
            if (!observed || !observed.value())
                page.push_back(unsafe());
            else
                page.push_back(*observed.value());
        }
        invalidated_ = false;
        return page;
    }
};
MaintenanceResult<std::unique_ptr<MaintenanceInventory>> Files::inventory(const MaintenanceContext& c,
                                                                          const InstanceLease& lease, InspectionMode mode) {
    auto valid = validateMaintenanceCall(c, c.operationId, MaintenanceStage::Inspect);
    if (!valid) return valid.error();
    if (!fs::validateInstanceLease(lease)) return safe::failure(c, MaintenanceStage::Inspect, MaintenanceError::UnsafePath);
    return std::unique_ptr<MaintenanceInventory>(new Inventory(c, lease, mode, *this, keys_));
}
}  // namespace
Result<Sha256> contentTailPostcondition(const TruncateUnconfirmedTail& t) {
    if (!t.checkpoint || !t.versionDigest || t.checkpoint->seal || t.checkpoint->confirmed != t.confirmed || !contentLayout(*t.checkpoint))
        return ErrorCode::InvalidArgument;
    return sqlite::detail::tailPostcondition(t);
}
Result<std::unique_ptr<MaintenanceFileStore>> detail::makeLocalMaintenanceFileStore(
    std::shared_ptr<system::maintenance::Io> io, const ContentProtection* keys) {
    if (!io) return ErrorCode::InvalidArgument;
    return std::unique_ptr<MaintenanceFileStore>(new Files(std::move(io), keys));
}
Result<std::unique_ptr<MaintenanceFileStore>> makeLocalMaintenanceFileStore(const ContentProtection& keys, ContentReader* capture) {
    if (capture) {
        auto binding = capture->contentBinding();
        if (!binding || !(binding.value() == keys.binding())) return ErrorCode::IntegrityError;
    }
    return std::unique_ptr<MaintenanceFileStore>(new Files(keys, capture));
}
Result<std::unique_ptr<MaintenanceFileStore>> makeLocalMaintenanceFileStore() { return std::unique_ptr<MaintenanceFileStore>(new Files); }
}  // namespace anof::infrastructure::storage
