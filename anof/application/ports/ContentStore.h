#pragma once
#include <anof/application/ports/InstancePreparation.h>
#include <anof/application/ports/StorageRepository.h>
#include <anof/application/ports/TransferFileStore.h>
#include <anof/domain/transfer/Content.h>

namespace anof {
// 只传递密钥所有者和公开绑定，应用层不能读取原始密钥。
class ContentProtection {
public:
    ContentProtection() = default;
    ContentProtection(const ContentProtection&) = delete;
    ContentProtection& operator=(const ContentProtection&) = delete;
    virtual ~ContentProtection() = default;
    virtual ContentBinding binding() const noexcept = 0;
};
enum class ContentError {
    NotFound, AlreadyExists, NoSpace, Transient, UnknownEffect,
    InvalidKeyFile, BindingMismatch, UnsupportedFormat, Envelope, Authentication, Integrity
};
template <class T>
using ContentResult = std::variant<T, ContentError>;
using ContentStatus = ContentResult<std::monostate>;
class ContentKeyStore {
public:
    virtual ~ContentKeyStore() = default;
    // 调用方传入所有禁入目录。仅新建可省略 expected，明文同样返回非空保护对象。
    virtual ContentResult<std::unique_ptr<ContentProtection>> load(
        const ContentConfiguration&, const std::vector<std::filesystem::path>& excludedRoots,
        std::optional<ContentBinding> expected) = 0;
};

// 保护对象和配置持有者均先于 lease 析构。失败不产生部分可用的实例。
struct ProtectedInstance {
    std::unique_ptr<InstanceLease> lease;
    InstanceConfiguration configuration;
    std::unique_ptr<ContentProtection> protection;
    ProtectedInstance(std::unique_ptr<InstanceLease> lock, InstanceConfiguration config, std::unique_ptr<ContentProtection> keys)
        : lease(std::move(lock)), configuration(std::move(config)), protection(std::move(keys)) {}
    ProtectedInstance(ProtectedInstance&&) = default;
    ProtectedInstance& operator=(ProtectedInstance&&) = delete;
    bool matches(const ContentBinding& expected) const noexcept {
        return lease && protection && expected.valid() && configuration.content.format == expected.format &&
               protection->binding() == expected;
    }
};
class ContentBindingReader {
public:
    virtual ~ContentBindingReader() = default;
    // 持锁只读核对 format、数据库与配置，初始化 pending 走已有的初始化入口。
    virtual ContentResult<ContentBinding> readBinding(const InstanceLease&) = 0;
};

// 持锁后先验配置和持久绑定。工厂即使误返空指针或错误的实例密钥也不得交给文件线程。
inline ContentResult<ProtectedInstance> protectInstance(
    std::unique_ptr<InstanceLease> lease, InstanceConfiguration config, ContentBindingReader& bindings,
    ContentKeyStore& keys, std::vector<std::filesystem::path> excluded = {}) {
    if (!lease || !lease->root().is_absolute()) return ContentError::Integrity;
    excluded.push_back(lease->root());
    if (!validateContentConfiguration(config.content)) return ContentError::InvalidKeyFile;
    for (const auto& root : excluded) {
        if (!root.is_absolute() || !validateContentConfiguration(config.content, root))
            return ContentError::InvalidKeyFile;
    }
    auto stored = bindings.readBinding(*lease);
    if (auto* error = std::get_if<ContentError>(&stored)) return *error;
    auto binding = std::get<ContentBinding>(stored);
    if (!binding.valid() || binding.format != config.content.format) return ContentError::BindingMismatch;
    auto loaded = keys.load(config.content, excluded, binding);
    if (auto* error = std::get_if<ContentError>(&loaded)) return *error;
    ProtectedInstance result{ std::move(lease), std::move(config),
                              std::get<std::unique_ptr<ContentProtection>>(std::move(loaded)) };
    if (!result.matches(binding)) return ContentError::BindingMismatch;
    return result;
}

// 不在这里提交。调用方必须在同一个写事务中处理两个操作的失败。
inline Result<void> publishContentReservation(StorageRepository& storage, const ContentDescriptor& content) {
    const auto amounts = contentCharge(content.format, content.length);
    if (!amounts) return amounts.error();
    const auto& c = amounts.value();
    auto published = storage.publishReservation(c.retained);
    if (!published || c.reservation == c.retained) return published;
    return storage.releaseReservation(ByteCount::from(c.reservation.value() - c.retained.value()).value());
}

// 和 TransferReadSnapshot / TransferTransaction 同一对象上的扩展。返回值不借用数据库内存。
class ContentReader {
public:
    virtual ~ContentReader() = default;
    virtual Result<ContentBinding> contentBinding() = 0;
    virtual Result<ContentCheckpoint> checkpoint(UploadId) = 0;
    virtual Result<ContentCheckpoint> checkpoint(BlobId) = 0;
    virtual Result<VersionWindow> versions(ContentId, VersionRange) = 0;
    virtual Result<ByteCount> unwrittenPhysicalBytes() = 0;
};
class ContentRepository : public ContentReader {
public:
    // 下列操作和上传行、配额、存储账本同事务。失败回滚整个事务。
    virtual Result<void> registerContent(UploadId, const ContentDescriptor&) = 0;
    virtual Result<void> confirmPatch(UploadId, const ContentPatch&) = 0;
    virtual Result<void> confirmSeal(UploadId, UploadGeneration, const Sha256&) = 0;
    virtual Result<void> publishContent(UploadId, UploadGeneration, BlobId) = 0;
    virtual Result<void> releaseContent(UploadId, UploadGeneration) = 0;
    virtual Result<void> releaseContent(BlobId) = 0;
};
class ContentIdGenerator {
public:
    virtual ~ContentIdGenerator() = default;
    virtual Result<ContentId> contentId() = 0;
};

// 磁盘线程独占只读连接。每次调用返回前结束快照，包括尚未发布的对象路径。
class ContentIndex {
public:
    virtual ~ContentIndex() = default;
    virtual Result<ContentCheckpoint> checkpoint(const TransferFileKey&) = 0;
    virtual Result<VersionWindow> versions(ContentId, VersionRange) = 0;
};

enum class ContentAccess { Read, Append, Verify, Recover };
struct ContentObservation {
    FileEvidence main;
    std::optional<FileEvidence> slotA{}, slotB{};
};
// 每个句柄绑定一个磁盘线程和一个确认点。所有窗口、缓冲区只借用到当前调用返回。
class ContentFile {
public:
    virtual ~ContentFile() = default;
    virtual ContentResult<ContentObservation> observe() = 0;
    virtual ContentStatus read(UploadOffset, std::size_t count, const VersionWindow&, TransferBlock&) = 0;
    // 追加时仅第一块可能需要旧尾版本。syncPatch 成功只表示可提交。
    virtual ContentStatus write(UploadOffset, const TransferBlock&) = 0;
    virtual ContentResult<ContentPatch> syncPatch(UploadGeneration) = 0;
    virtual ContentStatus sealAndSync(const Sha256&) = 0;
    // 重新打开时传入权威确认点。仅在已核实前缀后回退或删除废槽。
    virtual ContentStatus reconcileAndSync() = 0;
};
struct ContentInventoryEntry {
    InventoryEntry entry;
    // A/B 只能与已识别的 TemporaryFile 配对，entry.size 仍是该文件的物理长度。
    TailSlot slot = TailSlot::None;
};
class ContentFileStore {
public:
    virtual ~ContentFileStore() = default;
    virtual ContentResult<Page<ContentInventoryEntry, InventoryCursor>> contentInventory(
        InventoryArea, PageSize, std::optional<InventoryCursor>) = 0;
    virtual ContentStatus createContent(UploadId, const ContentDescriptor&) = 0;
    // Append 携带已确认尾版本，其他场合传空窗口。Recover 允许存在未确认后缀。
    virtual ContentResult<std::unique_ptr<ContentFile>> openContent(
        const TransferFileKey&, const ContentCheckpoint&, ContentAccess, const VersionWindow&) = 0;
    // 调用方持有独占资格并已核对全文。恢复目标已存在时只补同步，不重新改名。
    virtual ContentStatus publishContent(UploadId, BlobId, const ContentCheckpoint&) = 0;
    virtual ContentStatus syncPublishedContent(UploadId, BlobId, const ContentCheckpoint&) = 0;
    virtual ContentStatus removeContent(const TransferFileKey&, const ContentDescriptor&) = 0;
};
class ContentFileFactory {
public:
    virtual ~ContentFileFactory() = default;
    // lease、protection 均由外层持有，必须晚于所有句柄及工厂实例释放。
    virtual ContentResult<std::unique_ptr<ContentFileStore>> open(
        const InstanceLease&, const ContentProtection&) = 0;
};
}  // namespace anof
