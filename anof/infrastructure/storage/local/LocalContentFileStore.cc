#include <anof/application/ports/ContentPatchCleanup.h>
#include <anof/domain/transfer/ContentEncoding.h>
#include <anof/infrastructure/crypto/internal/ContentProtection.h>
#include <anof/infrastructure/storage/local/internal/ContentIO.h>
#include <anof/infrastructure/storage/local/internal/ContentVerification.h>
#include <anof/infrastructure/system/internal/BoundedFileRead.h>
#include <anof/infrastructure/system/internal/InitializationFiles.h>
#include <anof/infrastructure/system/internal/InstanceFiles.h>
#include <anof/infrastructure/system/internal/MaintenanceFiles.h>
#include <fcntl.h>
#include <sodium.h>
#include <unistd.h>

#include <algorithm>
#include <thread>

namespace anof::infrastructure::storage {
namespace {
using Error = ContentError;
using Protection = crypto::detail::SodiumContentProtection;
using IO = detail::ContentIO;
using Byte = unsigned char;
constexpr auto block = kContentBlockBytes;
static_assert(sizeof(off_t) >= 8 && crypto_aead_xchacha20poly1305_ietf_NPUBBYTES == kContentVersionBytes);
static_assert(crypto_aead_xchacha20poly1305_ietf_ABYTES + kContentVersionBytes == kContentRecordOverhead);
void require(bool ok, Error code = Error::Integrity) {
    if (!ok) throw code;
}
template <class T, class F>
ContentResult<T> guard(F work) {
    try {
        return work();
    } catch (Error error) {
        return error;
    } catch (const std::bad_alloc&) {
        return Error::Transient;
    } catch (...) {
        return Error::Integrity;
    }
}
template <class T>
T take(FileResult<T> result) {
    if (auto* e = std::get_if<TransferFileError>(&result)) {
        switch (*e) {
        case TransferFileError::NotFound:
            throw Error::NotFound;
        case TransferFileError::AlreadyExists:
            throw Error::AlreadyExists;
        case TransferFileError::NoSpace:
            throw Error::NoSpace;
        case TransferFileError::Transient:
            throw Error::Transient;
        case TransferFileError::UnknownEffect:
            throw Error::UnknownEffect;
        default:
            throw Error::Integrity;
        }
    }
    return std::move(std::get<T>(result));
}
template <class T>
T checked(Result<T> result) {
    require(result.hasValue());
    return std::move(result).value();
}
using Key = crypto::detail::ContentKey;
BlockVersion encrypt(Byte* output, const Key& key, const ContentAssociatedData& aad, const Byte* input, std::size_t size) {
    BlockVersion nonce{};
    randombytes_buf(nonce.data(), nonce.size());
    std::copy(nonce.begin(), nonce.end(), output);
    unsigned long long n = 0;
    require(!crypto_aead_xchacha20poly1305_ietf_encrypt(output + nonce.size(), &n, input, size, aad.data(), aad.size(),
                                                        nullptr, nonce.data(), key.bytes.data()) &&
            n == size + 16);
    return nonce;
}
void decrypt(Byte* output, const Key& key, const ContentAssociatedData& aad, const Byte* input, std::size_t size, Error error) {
    unsigned long long n = 0;
    require(!crypto_aead_xchacha20poly1305_ietf_decrypt(output, &n, nullptr, input + kContentVersionBytes, size + 16,
                                                        aad.data(), aad.size(), input, key.bytes.data()) &&
                n == size,
            error);
}
struct Context {
    std::unique_ptr<IO> io;
    const Protection& protection;
    const InstanceLease& lease;
    void validate(const ContentDescriptor& c) const {
        require(system::detail::validateInstanceLease(lease).hasValue());
        require(c.format == protection.identity.format, Error::BindingMismatch);
    }
    std::optional<FileEvidence> evidence(const TransferFileKey& key, TailSlot slot) {
        auto result = io->openPart(key, false, slot);
        if (auto* error = std::get_if<TransferFileError>(&result); error && *error == TransferFileError::NotFound) return {};
        return take(io->stat(*take(std::move(result)))).evidence;
    }
};
template <class Port>
class FileStream : public Port {
    std::shared_ptr<Context> ctx_;
    IO& io_;
    TransferFileKey key_;
    ContentCheckpoint point_;
    ContentAccess access_;
    ContentLayout layout_;
    OwnedTransferFile main_, tail_, newTail_;
    std::optional<SyncedContentPatch> synced_;
    const std::thread::id owner_ = std::this_thread::get_id();
    bool finished_ = false;
    TailSlot newSlot_ = TailSlot::None;
    Key dek_;
    crypto::detail::SecretBuffer<Byte, block> plain_;
    std::array<Byte, block + kContentRecordOverhead> record_{};
    std::int64_t end_, verified_ = 0;
    VersionWindow changed_;
    crypto_hash_sha256_state hash_{};
    bool closed_ = false;

    bool encrypted() const { return point_.content.format != ContentFormat::Plain; }
    bool temporary() const { return std::holds_alternative<TemporaryFile>(key_); }
    void valid() const {
        require(!closed_ && (access_ != ContentAccess::Append || owner_ == std::this_thread::get_id()));
        ctx_->validate(point_.content);
    }
    ContentAssociatedData aad(ContentRecord role, std::int64_t index, std::int64_t size) const {
        return checked(contentAssociatedData(point_.content, role, index, size));
    }
    std::int64_t position(std::int64_t index) const { return checked(contentBlockPosition(point_.content, index)).value(); }
    ContentObservation observation() {
        ContentObservation result{ take(io_.stat(*main_)).evidence };
        if (temporary()) {
            result.slotA = ctx_->evidence(key_, TailSlot::A);
            result.slotB = ctx_->evidence(key_, TailSlot::B);
        }
        return result;
    }
    // stat checks the held descriptor against its original directory entry.
    ContentObservation patchObservation() {
        ContentObservation result{ take(io_.stat(*main_)).evidence };
        auto slot = [&](TailSlot name) -> std::optional<FileEvidence> {
            if (name == point_.slot) return take(io_.stat(*tail_)).evidence;
            if (name == newSlot_) return take(io_.stat(*newTail_)).evidence;
            require(!ctx_->evidence(key_, name));
            return {};
        };
        result.slotA = slot(TailSlot::A);
        result.slotB = slot(TailSlot::B);
        return result;
    }
    void readBlock(std::int64_t index, const BlockVersion& version) {
        const auto size = std::min(block, point_.confirmed.value() - index * block);
        const bool tail = point_.slot != TailSlot::None && index == layout_.versions - 1;
        require(size > 0 && (!tail || tail_));
        take(io_.load(tail ? *tail_ : *main_, tail ? 0 : position(index), record_.data(), static_cast<std::size_t>(size + 40)));
        require(!sodium_memcmp(version.data(), record_.data(), version.size()), Error::Authentication);
        decrypt(plain_.bytes.data(), dek_, aad(tail ? ContentRecord::Tail : ContentRecord::Main, index, size),
                record_.data(), static_cast<std::size_t>(size), Error::Authentication);
    }
    void flush(std::int64_t size, TailSlot slot) {
        auto index = changed_.first + static_cast<std::int64_t>(changed_.versions.size());
        const bool tail = slot != TailSlot::None;
        require(changed_.versions.size() < kContentWindowLimit);
        auto nonce = encrypt(record_.data(), dek_, aad(tail ? ContentRecord::Tail : ContentRecord::Main, index, size),
                             plain_.bytes.data(), static_cast<std::size_t>(size));
        const auto n = static_cast<std::size_t>(size + 40);
        if (tail) {
            newTail_ = take(io_.createPart(std::get<TemporaryFile>(key_).id, slot));
            take(io_.store(*newTail_, 0, record_.data(), n));
            take(io_.syncData(*newTail_));
        } else {
            auto at = position(index);
            require(take(io_.stat(*main_)).size.value() == at);
            take(io_.store(*main_, at, record_.data(), n));
        }
        changed_.versions.push_back(nonce);
        sodium_memzero(plain_.bytes.data(), plain_.bytes.size());
    }

public:
    FileStream(std::shared_ptr<Context> ctx, TransferFileKey key, ContentCheckpoint point, ContentAccess access, const VersionWindow& old)
        : ctx_(std::move(ctx)), io_(*ctx_->io), key_(key), point_(point), access_(access), layout_(checked(contentLayout(point))), end_(point.confirmed.value()), changed_{ point.content.id, encrypted() ? end_ / block : 0, {} } {
        valid();
        const bool append = access == ContentAccess::Append;
        const bool recover = access == ContentAccess::Recover;
        require(append || recover || access == ContentAccess::Read || access == ContentAccess::Verify);
        require(temporary() || (point.seal && access == ContentAccess::Read));
        require(!(point.seal && (append || access == ContentAccess::Verify)));
        require(access != ContentAccess::Verify || point.confirmed.value() == point.content.length.value());
        VersionRange need{};
        if (append && point.slot != TailSlot::None) need = { layout_.versions - 1, 1 };
        checked(validateVersions(point.content, need, old));
        main_ = take(io_.open(key, access != ContentAccess::Read));
        auto observed = observation();
        auto bytes = observed.main.size.value();
        require(recover && !point.seal ? bytes >= layout_.mainBytes.value() : bytes == layout_.mainBytes.value());
        if (!recover || point.seal || !encrypted()) {
            require(observed.slotA.has_value() == (point.slot == TailSlot::A));
            require(observed.slotB.has_value() == (point.slot == TailSlot::B));
        }
        if (encrypted()) {
            auto prefix = checked(contentPrefix(point.content));
            take(io_.load(*main_, 0, record_.data(), kContentHeaderBytes));
            require(std::equal(prefix.begin(), prefix.end(), record_.begin()));
            decrypt(dek_.bytes.data(), ctx_->protection.key, aad(ContentRecord::Envelope, 0, 32),
                    record_.data() + prefix.size(), 32, Error::Envelope);
            if (point.seal) {
                take(io_.load(*main_, bytes - kContentSealBytes, record_.data(), kContentSealBytes));
                decrypt(plain_.bytes.data(), dek_, aad(ContentRecord::Seal, layout_.versions, 32), record_.data(), 32, Error::Authentication);
                require(!sodium_memcmp(plain_.bytes.data(), point.seal->bytes().data(), 32), Error::Authentication);
            }
            if (point.slot != TailSlot::None) {
                tail_ = take(io_.openPart(key_, false, point.slot));
                require(take(io_.stat(*tail_)).size == layout_.tailBytes);
                if (append) readBlock(need.first, old.versions.front());
            }
        }
        crypto_hash_sha256_init(&hash_);
    }
    ~FileStream() override { sodium_memzero(&hash_, sizeof(hash_)); }
    ContentResult<ContentObservation> observe() override {
        return guard<ContentObservation>([&] { valid(); return observation(); });
    }
    ContentStatus read(UploadOffset at, std::size_t count, const VersionWindow& window, TransferBlock& out) override {
        out.size = 0;
        auto result = guard<std::monostate>([&] {
            valid();
            require(access_ != ContentAccess::Append);
            auto range = checked(contentRange(point_, at, count));
            checked(validateVersions(point_.content, range, window));
            if (!encrypted())
                take(io_.load(*main_, at.value(), out.bytes.data(), count));
            else {
                auto offset = at.value();
                std::size_t done = 0;
                for (const auto& nonce : window.versions) {
                    readBlock(offset / block, nonce);
                    auto pos = static_cast<std::size_t>(offset % block);
                    auto n = std::min(count - done, plain_.bytes.size() - pos);
                    std::copy_n(plain_.bytes.data() + pos, n, out.bytes.data() + done);
                    done += n;
                    offset += static_cast<std::int64_t>(n);
                }
                require(done == count);
            }
            if (access_ != ContentAccess::Read && at.value() == verified_) {
                crypto_hash_sha256_update(&hash_, out.bytes.data(), count);
                verified_ += static_cast<std::int64_t>(count);
            }
            out.size = count;
            return std::monostate{};
        });
        if (std::holds_alternative<Error>(result)) {
            sodium_memzero(out.bytes.data(), out.bytes.size());
            closed_ = true;
        }
        return result;
    }
    ContentStatus write(UploadOffset at, const TransferBlock& input) override {
        return guard<std::monostate>([&] {
            valid();
            closed_ = true;
            require(access_ == ContentAccess::Append && at.value() == end_ && input.size && input.size <= input.bytes.size());
            auto n = static_cast<std::int64_t>(input.size);
            require(n <= point_.content.length.value() - end_ && n <= kMaxPatchBytes - (end_ - point_.confirmed.value()));
            if (!encrypted()) {
                take(io_.store(*main_, end_, input.bytes.data(), input.size));
                end_ += n;
            } else {
                std::size_t pos = 0;
                while (pos < input.size) {
                    auto fill = static_cast<std::size_t>(end_ % block);
                    auto amount = std::min(plain_.bytes.size() - fill, input.size - pos);
                    std::copy_n(input.bytes.data() + pos, amount, plain_.bytes.data() + fill);
                    pos += amount;
                    end_ += static_cast<std::int64_t>(amount);
                    if (!(end_ % block)) flush(block, TailSlot::None);
                }
            }
            closed_ = false;
            return std::monostate{};
        });
    }
    ContentResult<ContentPatch> syncPatch(UploadGeneration generation) override {
        return guard<ContentPatch>([&] {
            valid();
            closed_ = true;
            require(access_ == ContentAccess::Append && end_ > point_.confirmed.value());
            auto slot = TailSlot::None;
            if (encrypted() && end_ % block) {
                if (end_ < point_.content.length.value()) slot = point_.slot == TailSlot::A ? TailSlot::B : TailSlot::A;
                flush(end_ % block, slot);
            }
            take(io_.syncData(*main_));
            take(io_.syncUploads());
            ContentPatch patch{ generation, point_.confirmed, checked(UploadOffset::from(end_)), slot, std::move(changed_) };
            newSlot_ = checked(confirmContentPatch(point_, generation, patch)).slot;
            synced_.emplace(std::get<TemporaryFile>(key_).id, point_, patch, patchObservation());
            return patch;
        });
    }

protected:
    ContentStatus finish(const CommittedContentPatch& receipt) {
        return guard<std::monostate>([&] {
            require(!finished_);
            finished_ = true;
            require(synced_ && owner_ == std::this_thread::get_id());
            ctx_->validate(point_.content);
            auto old = synced_->consume(receipt, patchObservation());
            if (auto* error = std::get_if<Error>(&old)) throw *error;
            auto slot = std::get<TailSlot>(old);
            if (slot != TailSlot::None) take(io_.removeOldTail(*tail_, receipt.upload, slot));
            return std::monostate{};
        });
    }

public:
    ContentStatus sealAndSync(const Sha256& digest) override {
        return guard<std::monostate>([&] {
            valid();
            closed_ = true;
            require(access_ == ContentAccess::Verify && verified_ == end_);
            std::array<Byte, 32> actual{};
            crypto_hash_sha256_final(&hash_, actual.data());
            require(actual == digest.bytes(), Error::Authentication);
            require(take(io_.stat(*main_)).size == layout_.mainBytes);
            if (encrypted()) {
                encrypt(record_.data(), dek_, aad(ContentRecord::Seal, layout_.versions, 32), actual.data(), 32);
                take(io_.store(*main_, layout_.mainBytes.value(), record_.data(), kContentSealBytes));
            }
            return take(io_.syncData(*main_));
        });
    }
    ContentStatus syncEvidence() {
        return guard<std::monostate>([&] {
            valid();
            require(access_ == ContentAccess::Recover && verified_ == end_);
            if (tail_) take(io_.syncData(*tail_));
            take(io_.syncData(*main_));
            return take(io_.syncUploads());
        });
    }
    ContentStatus reconcileAndSync() override {
        return guard<std::monostate>([&] {
            valid();
            closed_ = true;
            require(access_ == ContentAccess::Recover && verified_ == end_);
            if (point_.seal) {
                std::array<Byte, 32> actual{};
                crypto_hash_sha256_final(&hash_, actual.data());
                require(actual == point_.seal->bytes(), Error::Authentication);
            }
            if (tail_) take(io_.syncData(*tail_));
            auto actual = take(io_.stat(*main_)).size;
            require(actual.value() >= layout_.mainBytes.value());
            if (actual == layout_.mainBytes)
                take(io_.syncData(*main_));
            else
                take(io_.truncateAndSync(*main_, checked(UploadOffset::from(layout_.mainBytes.value()))));
            if (encrypted()) {
                for (auto slot : { TailSlot::A, TailSlot::B })
                    if (slot != point_.slot) take(io_.removePart(key_, slot));
            }
            return take(io_.syncUploads());
        });
    }
};
using Stream = FileStream<ContentFile>;
class AppendStream final : public FileStream<ContentAppendFile> {
public:
    using FileStream::FileStream;
    ContentStatus finishCommittedPatch(const CommittedContentPatch& receipt) override { return finish(receipt); }
};

class Files final : public ContentFileStore {
    std::shared_ptr<Context> ctx_;
    void verify(const TransferFileKey& key, const ContentCheckpoint& p) {
        require(p.seal.has_value());
        Stream stream(ctx_, key, p, ContentAccess::Read, { p.content.id, 0, {} });
    }

public:
    explicit Files(std::shared_ptr<Context> ctx) : ctx_(std::move(ctx)) {}
    ContentResult<Page<ContentInventoryEntry, InventoryCursor>> contentInventory(
        InventoryArea area, PageSize size, std::optional<InventoryCursor> cursor) override {
        return guard<Page<ContentInventoryEntry, InventoryCursor>>([&] {
            require(system::detail::validateInstanceLease(ctx_->lease).hasValue());
            auto page = take(ctx_->io->inventory(area, size, cursor));
            Page<ContentInventoryEntry, InventoryCursor> result;
            result.next = page.next;
            for (auto& e : page.items) {
                auto slot = TailSlot::None;
                const auto& name = e.relativeName;
                if (area == InventoryArea::Uploads && name.size() == 43 &&
                    (name.substr(36) == ".part.a" || name.substr(36) == ".part.b")) {
                    auto id = UploadId::parse(name.substr(0, 36));
                    if (id && id.value().toString() == name.substr(0, 36)) {
                        e.knownKey = TemporaryFile{ id.value() };
                        slot = name.back() == 'a' ? TailSlot::A : TailSlot::B;
                    }
                }
                result.items.push_back({ std::move(e), slot });
            }
            return result;
        });
    }
    ContentStatus createContent(UploadId id, const ContentDescriptor& c) override {
        return guard<std::monostate>([&] {
            ctx_->validate(c);
            for (auto slot : { TailSlot::A, TailSlot::B }) require(!ctx_->evidence(TemporaryFile{ id }, slot));
            auto f = take(ctx_->io->createPart(id, TailSlot::None));
            if (c.format != ContentFormat::Plain) {
                std::array<Byte, kContentHeaderBytes> header{};
                auto prefix = checked(contentPrefix(c));
                std::copy(prefix.begin(), prefix.end(), header.begin());
                Key key;
                randombytes_buf(key.bytes.data(), 32);
                encrypt(header.data() + prefix.size(), ctx_->protection.key,
                        checked(contentAssociatedData(c, ContentRecord::Envelope, 0, 32)), key.bytes.data(), 32);
                take(ctx_->io->store(*f, 0, header.data(), header.size()));
            }
            take(ctx_->io->syncData(*f));
            return take(ctx_->io->syncUploads());
        });
    }
    ContentResult<std::unique_ptr<ContentFile>> openContent(const TransferFileKey& key, const ContentCheckpoint& p,
                                                            ContentAccess access, const VersionWindow& window) override {
        return guard<std::unique_ptr<ContentFile>>([&]() -> std::unique_ptr<ContentFile> {
            if (access == ContentAccess::Append) return std::make_unique<AppendStream>(ctx_, key, p, access, window);
            return std::make_unique<Stream>(ctx_, key, p, access, window);
        });
    }
    ContentStatus publishContent(UploadId id, BlobId blob, const ContentCheckpoint& p) override {
        return guard<std::monostate>([&] {
            verify(TemporaryFile{ id }, p);
            return take(ctx_->io->publish(id, blob));
        });
    }
    ContentStatus syncPublishedContent(UploadId id, BlobId blob, const ContentCheckpoint& p) override {
        return guard<std::monostate>([&] {
            verify(ObjectFile{ blob }, p);
            for (auto slot : { TailSlot::A, TailSlot::B }) require(!ctx_->evidence(TemporaryFile{ id }, slot));
            return take(ctx_->io->syncPublication(id, blob));
        });
    }
    ContentStatus removeContent(const TransferFileKey& key, const ContentDescriptor& c) override {
        return guard<std::monostate>([&] {
            ctx_->validate(c);
            auto main = ctx_->evidence(key, TailSlot::None);
            if (main && c.format != ContentFormat::Plain) {
                auto file = take(ctx_->io->open(key, false));
                std::array<Byte, kContentHeaderBytes> header{};
                take(ctx_->io->load(*file, 0, header.data(), header.size()));
                auto prefix = checked(contentPrefix(c));
                require(std::equal(prefix.begin(), prefix.end(), header.begin()));
                Key keyCheck;
                decrypt(keyCheck.bytes.data(), ctx_->protection.key, checked(contentAssociatedData(c, ContentRecord::Envelope, 0, 32)),
                        header.data() + prefix.size(), 32, Error::Envelope);
            }
            if (std::holds_alternative<TemporaryFile>(key)) {
                for (auto slot : { TailSlot::A, TailSlot::B })
                    if (ctx_->evidence(key, slot)) require(main && c.format != ContentFormat::Plain);
                for (auto slot : { TailSlot::A, TailSlot::B }) take(ctx_->io->removePart(key, slot));
            }
            return take(ctx_->io->removeAndSync(key));
        });
    }
};
std::shared_ptr<Context> openContext(const InstanceLease& lease, const ContentProtection& protection,
                                     const std::shared_ptr<detail::FileOperations>& ops) {
    auto* owner = dynamic_cast<const Protection*>(&protection);
    require(owner && owner->identity.valid(), Error::BindingMismatch);
    require(system::detail::validateInstanceLease(lease).hasValue());
    int dir = checked(system::detail::instanceDirectory(lease));
    struct stat pending{};
    require(::fstatat(dir, "initialization.pending", &pending, AT_SYMLINK_NOFOLLOW) != 0 && errno == ENOENT);
    auto fd = checked(system::detail::openPrivateFile(dir, "instance.json", false));
    auto text = checked(system::detail::readBoundedFile(fd.get(), 4096, ErrorCode::IntegrityError));
    ContentBinding binding;
    require(bool(system::detail::parseFormat(text, InitStage::Verify, &binding)), Error::UnsupportedFormat);
    require(binding == owner->identity, Error::BindingMismatch);
    auto files = take(detail::openLocalTransferFileStore(lease.root(), ops));
    auto* io = dynamic_cast<IO*>(files.get());
    require(io);
    files.release();
    return std::make_shared<Context>(Context{ std::unique_ptr<IO>(io), *owner, lease });
}

class Utilities final : public TransferUtilities {
    std::shared_ptr<Context> ctx_;

public:
    explicit Utilities(std::shared_ptr<Context> ctx) : ctx_(std::move(ctx)) {}
    FileResult<OwnedTransferHash> beginHash() override { return ctx_->io->beginHash(); }
    FileStatus updateHash(TransferHashState& hash, const TransferBlock& input) override {
        return ctx_->io->updateHash(hash, input);
    }
    FileResult<Sha256> finishHash(OwnedTransferHash hash) override { return ctx_->io->finishHash(std::move(hash)); }
    FileResult<DiskCapacity> capacity() override {
        if (!system::detail::validateInstanceLease(ctx_->lease)) return TransferFileError::Integrity;
        return ctx_->io->capacity();
    }
};

class Factory final : public ContentFileFactory {
    std::shared_ptr<detail::FileOperations> ops_;

public:
    explicit Factory(std::shared_ptr<detail::FileOperations> ops) : ops_(std::move(ops)) {}
    ContentResult<std::unique_ptr<ContentFileStore>> open(const InstanceLease& lease, const ContentProtection& protection) override {
        return guard<std::unique_ptr<ContentFileStore>>([&] {
            return std::make_unique<Files>(openContext(lease, protection, ops_));
        });
    }
};
}  // namespace
Result<std::unique_ptr<TransferUtilities>> openLocalTransferUtilities(const InstanceLease& lease, const ContentProtection& keys) {
    auto result = guard<std::unique_ptr<TransferUtilities>>([&] {
        return std::make_unique<Utilities>(openContext(lease, keys, std::make_shared<detail::FileOperations>()));
    });
    if (auto* error = std::get_if<Error>(&result))
        return *error == Error::Transient ? ErrorCode::InternalError : ErrorCode::IntegrityError;
    return std::move(std::get<0>(result));
}
Result<std::unique_ptr<ContentFileFactory>> detail::makeContentFactory(std::shared_ptr<FileOperations> ops) {
    if (!ops) return ErrorCode::InvalidArgument;
    return std::unique_ptr<ContentFileFactory>(new Factory(std::move(ops)));
}
Result<std::unique_ptr<ContentFileFactory>> makeLocalContentFileFactory() {
    return detail::makeContentFactory(std::make_shared<detail::FileOperations>());
}
}  // namespace anof::infrastructure::storage

namespace anof::infrastructure::storage::detail {
namespace {
struct Digest {
    crypto_hash_sha256_state state;
    Digest() { crypto_hash_sha256_init(&state); }
    ~Digest() { sodium_memzero(&state, sizeof(state)); }
    void append(const Byte* data, std::size_t n) { crypto_hash_sha256_update(&state, data, n); }
    Sha256 finish() {
        std::array<Byte, 32> bytes{};
        crypto_hash_sha256_final(&state, bytes.data());
        return Sha256(bytes);
    }
};
bool same(const std::optional<FileEvidence>& a, const std::optional<FileEvidence>& b) {
    return bool(a) == bool(b) && (!a || system::maintenance::same(*a, *b));
}
template <class T>
T unwrap(ContentResult<T> result) {
    if (auto* e = std::get_if<ContentError>(&result)) throw *e;
    return std::get<T>(std::move(result));
}
}  // namespace
// 备份树没有运行时锁文件或 uploads 目录。只读打开已定位的对象，版本只取自规范化数据库。
Result<void> verifyStoredContent(const MaintenanceContext& c, int fd, const BackupContent& entry, const ContentProtection& keys, sqlite::detail::OfflineContent& db) {
    try {
        const auto& b = entry.blob;
        auto p = checked(db.checkpoint(ObjectFile{ b.id }));
        require(p.content.id == b.contentId && p.content.length == b.size && p.content.format == b.format && p.seal == b.sha256);
        auto layout = checked(contentLayout(p));
        require(entry.stored.size == layout.mainBytes);
        if (b.format == ContentFormat::Plain) {
            require(entry.stored.sha256 == b.sha256);
            return {};
        }
        auto* owner = dynamic_cast<const Protection*>(&keys);
        require(owner && owner->identity.format == b.format);
        Key dek;
        crypto::detail::SecretBuffer<Byte, block> plain;
        std::array<Byte, block + 40> record{};
        off_t offset = 0;
        auto read = [&](std::size_t bytes) {
            std::size_t done = 0;
            while (done < bytes) {
                require(!c.cancelled.load());
                auto n = ::pread(fd, record.data() + done, bytes - done, offset);
                if (n < 0 && errno == EINTR) continue;
                require(n > 0);
                offset += n;
                done += static_cast<std::size_t>(n);
            }
        };
        read(kContentHeaderBytes);
        auto prefix = checked(contentPrefix(p.content));
        require(std::equal(prefix.begin(), prefix.end(), record.begin()));
        decrypt(dek.bytes.data(), owner->key, checked(contentAssociatedData(p.content, ContentRecord::Envelope, 0, 32)),
                record.data() + prefix.size(), 32, Error::Envelope);
        Digest hash;
        for (std::int64_t i = 0; i < layout.versions;) {
            auto versions = checked(db.versions(p.content.id, { i, static_cast<std::size_t>(std::min<std::int64_t>(kContentWindowLimit, layout.versions - i)) }));
            for (const auto& v : versions.versions) {
                auto n = std::min(block, b.size.value() - i * block);
                read(static_cast<std::size_t>(n + 40));
                require(!sodium_memcmp(v.data(), record.data(), v.size()));
                decrypt(plain.bytes.data(), dek, checked(contentAssociatedData(p.content, ContentRecord::Main, i, n)), record.data(), static_cast<std::size_t>(n), Error::Authentication);
                hash.append(plain.bytes.data(), static_cast<std::size_t>(n));
                ++i;
            }
        }
        read(kContentSealBytes);
        decrypt(plain.bytes.data(), dek, checked(contentAssociatedData(p.content, ContentRecord::Seal, layout.versions, 32)), record.data(), 32, Error::Authentication);
        require(hash.finish() == b.sha256 && !sodium_memcmp(plain.bytes.data(), b.sha256.bytes().data(), 32));
        return {};
    } catch (ContentError) {
        return ErrorCode::IntegrityError;
    }
}
Result<ContentObservation> checkContent(const MaintenanceContext& c, const InstanceLease& lease, const ContentProtection& keys, const TransferFileKey& key, const ContentCheckpoint& expected, InspectionMode mode, const TruncateUnconfirmedTail* tail, const MaintenanceEvidenceBinding* binding, ContentReader* capture) {
    try {
        require(!c.cancelled.load() && system::detail::validateInstanceLease(lease).hasValue());
        std::unique_ptr<sqlite::detail::OfflineContent> db;
        if (!capture || tail)
            db = checked(sqlite::detail::OfflineContent::open(lease.root() / ".anof", keys.binding()));
        else
            require(checked(capture->contentBinding()) == keys.binding());
        auto p = db ? checked(db->checkpoint(key)) : checked(std::visit([&](const auto& file) { return capture->checkpoint(file.id); }, key));
        require(p.content.id == expected.content.id && p.content.format == expected.content.format && p.content.length == expected.content.length &&
                p.confirmed == expected.confirmed && p.slot == expected.slot && p.seal == expected.seal);
        if (tail) checked(db->intent(*tail, binding));
        auto store = unwrap(checked(makeLocalContentFileFactory())->open(lease, keys));
        auto file = unwrap(store->openContent(key, p, std::holds_alternative<TemporaryFile>(key) ? ContentAccess::Recover : ContentAccess::Read, { p.content.id, 0, {} }));
        auto before = unwrap(file->observe());
        if (tail) {
            auto a = tail->slotA, b = tail->slotB;
            if (binding) {
                if (p.slot != TailSlot::A) a.reset();
                if (p.slot != TailSlot::B) b.reset();
                require(before.main.size == checked(contentLayout(p)).mainBytes && before.main.device == tail->before.device && before.main.inode == tail->before.inode);
            } else
                require(system::maintenance::same(tail->before, before.main));
            require(same(before.slotA, a) && same(before.slotB, b));
        }
        if (mode == InspectionMode::Quick && p.slot != TailSlot::None) {
            auto at = checked(UploadOffset::from(p.confirmed.value() - 1));
            auto range = checked(contentRange(p, at, 1));
            auto window = checked(db ? db->versions(p.content.id, range) : capture->versions(p.content.id, range));
            TransferBlock last;
            unwrap(file->read(at, 1, window, last));
            sodium_memzero(&last, sizeof(last));
        }
        if (mode == InspectionMode::Full) {
            Digest hash, versions;
            TransferBlock buffer;
            struct Wipe {
                TransferBlock& b;
                ~Wipe() { sodium_memzero(&b, sizeof(b)); }
            } wipe{ buffer };
            for (std::int64_t pos = 0; pos < p.confirmed.value();) {
                require(!c.cancelled.load());
                auto offset = checked(UploadOffset::from(pos));
                auto bytes = static_cast<std::size_t>(std::min<std::int64_t>(kTransferBlockBytes, p.confirmed.value() - pos));
                auto range = checked(contentRange(p, offset, bytes));
                auto window = checked(db ? db->versions(p.content.id, range) : capture->versions(p.content.id, range));
                for (const auto& v : window.versions) versions.append(v.data(), v.size());
                unwrap(file->read(offset, bytes, window, buffer));
                hash.append(buffer.bytes.data(), buffer.size);
                pos += static_cast<std::int64_t>(bytes);
            }
            if (p.seal) require(hash.finish() == *p.seal);
            if (tail) require(versions.finish() == tail->versionDigest);
        }
        auto after = unwrap(file->observe());
        require(system::maintenance::same(before.main, after.main) && same(before.slotA, after.slotA) && same(before.slotB, after.slotB));
        if (tail) {
            require(!c.cancelled.load());
            checked(db->intent(*tail, binding));
            if (std::holds_alternative<ContentError>(binding ? dynamic_cast<Stream&>(*file).syncEvidence() : file->reconcileAndSync())) return ErrorCode::CommitOutcomeUnknown;
            // 重新打开，排除废槽残留，核对主文件长度。
            auto fresh = unwrap(store->openContent(key, p, ContentAccess::Read, { p.content.id, 0, {} }));
            return unwrap(fresh->observe());
        }
        return after;
    } catch (ContentError) {
        return ErrorCode::IntegrityError;
    }
}
}  // namespace anof::infrastructure::storage::detail
