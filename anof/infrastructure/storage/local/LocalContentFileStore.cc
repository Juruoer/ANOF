// 本文件按确认点和块版本处理内容，底层定位读写与目录同步见 LocalTransferFileStore.cc。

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
/// 在受 guard 保护的调用内保留内容错误类别并终止当前操作。
void require(bool ok, Error code = Error::Integrity) {
    if (!ok) throw code;
}
/// 将同步工作中的内容异常和分配失败转回端口结果。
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
/// 取出文件操作结果并保留效果未知等需要调用方复核的错误。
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
/// 在已验证的内部路径取领域值，转换失败按证据矛盾处理。
template <class T>
T checked(Result<T> result) {
    require(result.hasValue());
    return std::move(result).value();
}
/// 主密钥和每份内容的数据密钥分别持有，离开作用域自动擦除。
using Key = crypto::detail::ContentKey;
/// 向调用方预留的记录写入新随机数、密文和标签，返回本次版本。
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
/// 按指定用途验证记录，认证通过后才能使用输出区。
void decrypt(Byte* output, const Key& key, const ContentAssociatedData& aad, const Byte* input, std::size_t size, Error error) {
    unsigned long long n = 0;
    require(!crypto_aead_xchacha20poly1305_ietf_decrypt(output, &n, nullptr, input + kContentVersionBytes, size + 16,
                                                        aad.data(), aad.size(), input, key.bytes.data()) &&
                n == size,
            error);
}
/// 为同一实例的内容句柄共享底层文件仓储和身份检查。
/// 每个句柄持有上下文，调用方须让租约和保护对象存活到最后一个句柄释放。
struct Context {
    std::unique_ptr<IO> io;
    const Protection& protection;
    const InstanceLease& lease;
    /// 操作前复核实例租约与描述符要求的内容格式。
    void validate(const ContentDescriptor& c) const {
        require(system::detail::validateInstanceLease(lease).hasValue());
        require(c.format == protection.identity.format, Error::BindingMismatch);
    }
    /// 按主文件或槽位采样，只有确实不存在才能返回空证据。
    std::optional<FileEvidence> evidence(const TransferFileKey& key, TailSlot slot) {
        auto result = io->openPart(key, false, slot);
        if (auto* error = std::get_if<TransferFileError>(&result); error && *error == TransferFileError::NotFound) return {};
        return take(io->stat(*take(std::move(result)))).evidence;
    }
};
/// 在创建线程上按固定的内容确认点读取、追加或恢复文件，Port 决定向调用方开放的操作。
/// 追加后先同步候选数据，再将增量交给元数据事务。明确提交后由追加句柄凭回执清理旧槽。
/// 提交结果未知时保留现有尾槽，重开后以持久确认点决定恢复范围。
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
    /// 拒绝跨线程或已经结束的操作，再核对内容绑定。
    void valid() const {
        require(!closed_ && (access_ != ContentAccess::Append || owner_ == std::this_thread::get_id()));
        ctx_->validate(point_.content);
    }
    /// 用内容描述、记录用途和块位置限定认证数据。
    ContentAssociatedData aad(ContentRecord role, std::int64_t index, std::int64_t size) const {
        return checked(contentAssociatedData(point_.content, role, index, size));
    }
    std::int64_t position(std::int64_t index) const { return checked(contentBlockPosition(point_.content, index)).value(); }
    /// 分别采集主文件和两个槽的状态，保留缺失信息。
    ContentObservation observation() {
        ContentObservation result{ take(io_.stat(*main_)).evidence };
        if (temporary()) {
            result.slotA = ctx_->evidence(key_, TailSlot::A);
            result.slotB = ctx_->evidence(key_, TailSlot::B);
        }
        return result;
    }
    /// 从仍持有的句柄核对新旧槽，未使用的槽须保持缺失。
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
    /// 按确认点选择记录位置，只有版本和认证均通过才能使用明文。
    void readBlock(std::int64_t index, const BlockVersion& version) {
        const auto size = std::min(block, point_.confirmed.value() - index * block);
        const bool tail = point_.slot != TailSlot::None && index == layout_.versions - 1;
        require(size > 0 && (!tail || tail_));
        take(io_.load(tail ? *tail_ : *main_, tail ? 0 : position(index), record_.data(), static_cast<std::size_t>(size + 40)));
        // 同一位置的旧密文也可能通过认证，必须另核对数据库确认的版本。
        require(!sodium_memcmp(version.data(), record_.data(), version.size()), Error::Authentication);
        decrypt(plain_.bytes.data(), dek_, aad(tail ? ContentRecord::Tail : ContentRecord::Main, index, size),
                record_.data(), static_cast<std::size_t>(size), Error::Authentication);
    }
    /// 把缓冲区写成新版本，未完成的尾块独占新槽，主文件只在末尾追加。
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
    /// 按访问模式验证布局和文件头，续写前须带上已确认尾块的版本。
    FileStream(std::shared_ptr<Context> ctx, TransferFileKey key, ContentCheckpoint point, ContentAccess access,
               const VersionWindow& old)
        : ctx_(std::move(ctx)),
          io_(*ctx_->io),
          key_(key),
          point_(point),
          access_(access),
          layout_(checked(contentLayout(point))),
          end_(point.confirmed.value()),
          changed_{ point.content.id, encrypted() ? end_ / block : 0, {} } {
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
        // 未封口上传在崩溃后可能多写了数据。只有恢复句柄可容忍后缀，短于已确认前缀始终是损坏。
        require(recover && !point.seal ? bytes >= layout_.mainBytes.value() : bytes == layout_.mainBytes.value());
        // 旧槽和候选槽可能同时存在，恢复时只按持久确认点选择读取位置。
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
    /// 从指定位置读取并验证完整范围。任一块失败会清空输出并关闭本次读取。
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
            // 随机读取可跳过中间块，只有连续前缀能作为封口和恢复的依据。
            if (access_ != ContentAccess::Read && at.value() == verified_) {
                crypto_hash_sha256_update(&hash_, out.bytes.data(), count);
                verified_ += static_cast<std::int64_t>(count);
            }
            out.size = count;
            return std::monostate{};
        });
        if (std::holds_alternative<Error>(result)) {
            // 跨块请求可能已复制前几块，后续认证失败必须一并清除，避免调用方消费部分明文。
            sodium_memzero(out.bytes.data(), out.bytes.size());
            closed_ = true;
        }
        return result;
    }
    /// 暂存不满块的原文，整块写出后仍须同步并提交确认点。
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
    /// 结束追加并同步文件和目录，返回供数据库确认的候选增量。
    ContentResult<ContentPatch> syncPatch(UploadGeneration generation) override {
        return guard<ContentPatch>([&] {
            valid();
            closed_ = true;
            require(access_ == ContentAccess::Append && end_ > point_.confirmed.value());
            auto slot = TailSlot::None;
            if (encrypted() && end_ % block) {
                // 确认点提交前旧槽仍是恢复依据，只有到达声明长度才把最后的短块写进主文件。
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
    /// 根据已提交的回执清理旧尾槽。原追加句柄只能尝试一次，失败后须重新打开并恢复。
    ContentStatus finish(const CommittedContentPatch& receipt) {
        return guard<std::monostate>([&] {
            require(!finished_);
            // 在核对回执前消费机会，避免在不确定的目录现场重复删除。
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
    /// 完整顺序验证且摘要一致后才能写入并同步封口。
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
    /// 对已经符合恢复结果的文件补同步，不再次截断。
    ContentStatus syncEvidence() {
        return guard<std::monostate>([&] {
            valid();
            require(access_ == ContentAccess::Recover && verified_ == end_);
            if (tail_) take(io_.syncData(*tail_));
            take(io_.syncData(*main_));
            return take(io_.syncUploads());
        });
    }
    /// 以数据库确认的前缀为下界，验证全部前缀后才截断和回收非活动槽。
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
            // 上次截断可能已改变长度却未达到持久化要求，长度相等也要同步。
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
/// 为追加句柄单独暴露提交后清理能力。
class AppendStream final : public FileStream<ContentAppendFile> {
public:
    using FileStream::FileStream;
    ContentStatus finishCommittedPatch(const CommittedContentPatch& receipt) override { return finish(receipt); }
};

/// 在同一实例内打开上传与对象句柄，负责内容发布和清理。
/// 移动前核对封口，移动后可按现场补做同步。元数据中的归属由调用方另行提交。
class Files final : public ContentFileStore {
    std::shared_ptr<Context> ctx_;
    /// 核对封口及文件布局，正文逐块验证由读取路径承担。
    void verify(const TransferFileKey& key, const ContentCheckpoint& p) {
        require(p.seal.has_value());
        Stream stream(ctx_, key, p, ContentAccess::Read, { p.content.id, 0, {} });
    }

public:
    explicit Files(std::shared_ptr<Context> ctx) : ctx_(std::move(ctx)) {}
    /// 分页识别上传主文件和两种尾槽，未知项保留供维护判断。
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
    /// 拒绝沿用遗留尾槽，为新上传独占创建主文件。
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
    /// 根据用途创建普通或可确认清理的追加句柄。
    ContentResult<std::unique_ptr<ContentFile>> openContent(const TransferFileKey& key, const ContentCheckpoint& p,
                                                            ContentAccess access, const VersionWindow& window) override {
        return guard<std::unique_ptr<ContentFile>>([&]() -> std::unique_ptr<ContentFile> {
            if (access == ContentAccess::Append) return std::make_unique<AppendStream>(ctx_, key, p, access, window);
            return std::make_unique<Stream>(ctx_, key, p, access, window);
        });
    }
    /// 验证临时文件的封口后不覆盖地移动到对象目录。
    ContentStatus publishContent(UploadId id, BlobId blob, const ContentCheckpoint& p) override {
        return guard<std::monostate>([&] {
            verify(TemporaryFile{ id }, p);
            return take(ctx_->io->publish(id, blob));
        });
    }
    /// 复核已移动的对象及源槽缺失，再补齐发布所需同步。
    ContentStatus syncPublishedContent(UploadId id, BlobId blob, const ContentCheckpoint& p) override {
        return guard<std::monostate>([&] {
            verify(ObjectFile{ blob }, p);
            for (auto slot : { TailSlot::A, TailSlot::B }) require(!ctx_->evidence(TemporaryFile{ id }, slot));
            return take(ctx_->io->syncPublication(id, blob));
        });
    }
    /// 先核对加密头归属，临时文件清理时先移除槽再移除主文件。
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
/// 在打开底层目录前拒绝待初始化实例及不匹配的内容绑定。
std::shared_ptr<Context> openContext(const InstanceLease& lease, const ContentProtection& protection,
                                     const std::shared_ptr<detail::FileOperations>& ops) {
    auto* owner = dynamic_cast<const Protection*>(&protection);
    require(owner && owner->identity.valid(), Error::BindingMismatch);
    require(system::detail::validateInstanceLease(lease).hasValue());
    int dir = checked(system::detail::instanceDirectory(lease));
    struct stat pending {};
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

/// 仅转发容量和增量摘要能力，避免上层绕过内容格式访问文件。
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

/// 创建绑定实例的内容文件仓储。工厂保存操作表，打开仓储时才借用具体实例的租约与保护对象。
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
/// 累积离线检查的摘要，退出时清理计算状态。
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
/// 仅在存在性一致且已有文件证据均相同时视为同一现场。
bool same(const std::optional<FileEvidence>& a, const std::optional<FileEvidence>& b) {
    return bool(a) == bool(b) && (!a || system::maintenance::same(*a, *b));
}
/// 移动取出结果或将内容错误交给外围检查统一处理。
template <class T>
T unwrap(ContentResult<T> result) {
    if (auto* e = std::get_if<ContentError>(&result)) throw *e;
    return std::get<T>(std::move(result));
}
}  // namespace
// 备份树没有运行时锁文件或 uploads 目录。只读打开已定位的对象，版本只取自规范化数据库。
Result<void> verifyStoredContent(const MaintenanceContext& c, int fd, const BackupContent& entry,
                                 const ContentProtection& keys, sqlite::detail::OfflineContent& db) {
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
            auto versions = checked(db.versions(p.content.id, { i, static_cast<std::size_t>(std::min<std::int64_t>(
                                                                       kContentWindowLimit, layout.versions - i)) }));
            for (const auto& v : versions.versions) {
                auto n = std::min(block, b.size.value() - i * block);
                read(static_cast<std::size_t>(n + 40));
                require(!sodium_memcmp(v.data(), record.data(), v.size()));
                decrypt(plain.bytes.data(), dek, checked(contentAssociatedData(p.content, ContentRecord::Main, i, n)),
                        record.data(), static_cast<std::size_t>(n), Error::Authentication);
                hash.append(plain.bytes.data(), static_cast<std::size_t>(n));
                ++i;
            }
        }
        read(kContentSealBytes);
        decrypt(plain.bytes.data(), dek,
                checked(contentAssociatedData(p.content, ContentRecord::Seal, layout.versions, 32)), record.data(), 32,
                Error::Authentication);
        require(hash.finish() == b.sha256 && !sodium_memcmp(plain.bytes.data(), b.sha256.bytes().data(), 32));
        return {};
    } catch (ContentError) {
        return ErrorCode::IntegrityError;
    }
}
Result<ContentObservation> checkContent(const MaintenanceContext& c, const InstanceLease& lease,
                                        const ContentProtection& keys, const TransferFileKey& key,
                                        const ContentCheckpoint& expected, InspectionMode mode,
                                        const TruncateUnconfirmedTail* tail, const MaintenanceEvidenceBinding* binding,
                                        ContentReader* capture) {
    try {
        require(!c.cancelled.load() && system::detail::validateInstanceLease(lease).hasValue());
        std::unique_ptr<sqlite::detail::OfflineContent> db;
        if (!capture || tail)
            db = checked(sqlite::detail::OfflineContent::open(lease.root() / ".anof", keys.binding()));
        else
            require(checked(capture->contentBinding()) == keys.binding());
        auto p = db ? checked(db->checkpoint(key)) : checked(std::visit([&](const auto& file) { return capture->checkpoint(file.id); }, key));
        require(p.content.id == expected.content.id && p.content.format == expected.content.format &&
                p.content.length == expected.content.length && p.confirmed == expected.confirmed &&
                p.slot == expected.slot && p.seal == expected.seal);
        if (tail) checked(db->intent(*tail, binding));
        auto store = unwrap(checked(makeLocalContentFileFactory())->open(lease, keys));
        auto file = unwrap(store->openContent(
            key, p, std::holds_alternative<TemporaryFile>(key) ? ContentAccess::Recover : ContentAccess::Read,
            { p.content.id, 0, {} }));
        auto before = unwrap(file->observe());
        if (tail) {
            auto a = tail->slotA, b = tail->slotB;
            if (binding) {
                if (p.slot != TailSlot::A) a.reset();
                if (p.slot != TailSlot::B) b.reset();
                require(before.main.size == checked(contentLayout(p)).mainBytes &&
                        before.main.device == tail->before.device && before.main.inode == tail->before.inode);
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
        // 完整检查按窗口读取，索引版本与明文摘要分别约束修复动作和封口。
        if (mode == InspectionMode::Full) {
            Digest hash, versions;
            TransferBlock buffer;
            /// 保护完整检查临时使用的原文块，取消、认证失败和正常返回均须清除。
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
            // 从检查到执行可能已有变化，改文件前重新核对数据库中的动作意图。
            checked(db->intent(*tail, binding));
            if (std::holds_alternative<ContentError>(binding ? dynamic_cast<Stream&>(*file).syncEvidence()
                                                             : file->reconcileAndSync()))
                return ErrorCode::CommitOutcomeUnknown;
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
