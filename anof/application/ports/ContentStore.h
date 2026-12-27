// 将实例密钥保护、事务内的内容索引和磁盘线程上的文件操作分开。

#pragma once
#include <anof/application/ports/InstancePreparation.h>
#include <anof/application/ports/StorageRepository.h>
#include <anof/application/ports/TransferFileStore.h>
#include <anof/domain/transfer/Content.h>

namespace anof {
/// 只传递密钥所有者和公开绑定，应用层不能读取原始密钥。
class ContentProtection {
public:
    ContentProtection() = default;
    ContentProtection(const ContentProtection&) = delete;
    ContentProtection& operator=(const ContentProtection&) = delete;
    virtual ~ContentProtection() = default;

    /// 返回本保护对象绑定的内容格式和密钥标识，不暴露密钥本身。
    virtual ContentBinding binding() const noexcept = 0;
};

/// 区分绑定不符、内容异常及底层操作失败，供恢复路径决定能否继续。
enum class ContentError {
    NotFound,
    AlreadyExists,
    NoSpace,
    Transient,
    UnknownEffect,
    InvalidKeyFile,
    BindingMismatch,
    UnsupportedFormat,
    Envelope,
    Authentication,
    Integrity
};

/// 携带内容操作的返回值或具体失败原因。
template <class T>
using ContentResult = std::variant<T, ContentError>;

/// 表示无返回值的内容操作是否成功。
using ContentStatus = ContentResult<std::monostate>;

/// 按实例绑定加载内容保护能力，密钥材料留在适配器内部。
class ContentKeyStore {
public:
    virtual ~ContentKeyStore() = default;

    /// 加载实例的内容保护对象并核对预期绑定。
    /// 调用方传入所有禁入目录。仅新建可省略 expected，明文同样返回非空保护对象。
    virtual ContentResult<std::unique_ptr<ContentProtection>> load(
        const ContentConfiguration&, const std::vector<std::filesystem::path>& excludedRoots,
        std::optional<ContentBinding> expected) = 0;
};

/// 将实例访问权、配置和已核验的内容保护对象一起交给启动方。
/// 保护对象和配置持有者均先于 lease 析构。失败不产生部分可用的实例。
struct ProtectedInstance {
    std::unique_ptr<InstanceLease> lease;
    InstanceConfiguration configuration;
    std::unique_ptr<ContentProtection> protection;
    ProtectedInstance(std::unique_ptr<InstanceLease> lock, InstanceConfiguration config, std::unique_ptr<ContentProtection> keys)
        : lease(std::move(lock)), configuration(std::move(config)), protection(std::move(keys)) {}
    ProtectedInstance(ProtectedInstance&&) = default;
    ProtectedInstance& operator=(ProtectedInstance&&) = delete;

    /// 核对实际加载的保护对象与预期绑定。
    bool matches(const ContentBinding& expected) const noexcept {
        return lease && protection && expected.valid() && configuration.content.format == expected.format &&
               protection->binding() == expected;
    }
};

/// 提供元数据中持久化的内容格式与密钥标识。
class ContentBindingReader {
public:
    virtual ~ContentBindingReader() = default;

    /// 持锁只读核对 format、数据库与配置，初始化 pending 走已有的初始化入口。
    virtual ContentResult<ContentBinding> readBinding(const InstanceLease&) = 0;
};

/// 为已锁定的实例装配与其存储格式匹配的内容保护对象。
/// 持锁后先验配置和持久绑定。工厂即使误返空指针或错误的实例密钥也不得交给文件线程。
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

/// 将发布后保留的字节转为实际占用，并归还备用尾槽的多余预留。
/// 不在这里提交。调用方必须在同一个写事务中处理两个操作的失败。
inline Result<void> publishContentReservation(StorageRepository& storage, const ContentDescriptor& content) {
    const auto amounts = contentCharge(content.format, content.length);
    if (!amounts) return amounts.error();
    const auto& c = amounts.value();
    auto published = storage.publishReservation(c.retained);
    if (!published || c.reservation == c.retained) return published;
    return storage.releaseReservation(ByteCount::from(c.reservation.value() - c.retained.value()).value());
}

/// 读取上传和已发布对象的内容描述、块版本以及尚未写入的物理预留。
/// 和 TransferReadSnapshot / TransferTransaction 同一对象上的扩展。返回值不借用数据库内存。
class ContentReader {
public:
    virtual ~ContentReader() = default;

    /// 读取实例绑定，打开文件前须与加载的保护对象核对。
    virtual Result<ContentBinding> contentBinding() = 0;

    /// 读取上传的已确认前缀和有效尾槽，未提交的磁盘后缀不计入进度。
    virtual Result<ContentCheckpoint> checkpoint(UploadId) = 0;

    /// 读取发布对象的内容描述和封口信息，供下载或离线检查使用。
    virtual Result<ContentCheckpoint> checkpoint(BlobId) = 0;

    /// 按内容标识读取连续块版本，结果只覆盖所请求的窗口。
    virtual Result<VersionWindow> versions(ContentId, VersionRange) = 0;

    /// 汇总尚需写入的物理承诺，供容量检查扣除。
    virtual Result<ByteCount> unwrittenPhysicalBytes() = 0;
};

/// 在当前事务内维护上传检查点、块版本和发布后的内容归属。
class ContentRepository : public ContentReader {
public:
    /// 随上传登记建立初始内容索引，失败时上传和预留必须一起回滚。
    virtual Result<void> registerContent(UploadId, const ContentDescriptor&) = 0;

    /// 与上传记录的条件替换共用事务。此处成功仅表示索引已更新，不能据此清理旧尾槽。
    virtual Result<void> confirmPatch(UploadId, const ContentPatch&) = 0;

    /// 按上传代次登记已同步的封口摘要。
    virtual Result<void> confirmSeal(UploadId, UploadGeneration, const Sha256&) = 0;

    /// 将内容索引从上传移交给发布对象，须与业务发布同事务。
    virtual Result<void> publishContent(UploadId, UploadGeneration, BlobId) = 0;

    /// 按上传代次释放未发布内容的索引，防止旧任务清理新进度。
    virtual Result<void> releaseContent(UploadId, UploadGeneration) = 0;

    /// 移除对象对应的内容索引，须与对象回收在同一事务内完成。
    virtual Result<void> releaseContent(BlobId) = 0;
};

/// 为新内容分配独立于上传和对象的身份。
class ContentIdGenerator {
public:
    virtual ~ContentIdGenerator() = default;

    /// 生成供内容描述和块版本共同引用的标识。
    virtual Result<ContentId> contentId() = 0;
};

/// 按需查询磁盘读写所需的内容索引，避免把元数据事务带到磁盘线程。
/// 磁盘线程独占只读连接。每次调用返回前结束快照，包括尚未发布的对象路径。
class ContentIndex {
public:
    virtual ~ContentIndex() = default;

    /// 读取对应内容的权威确认点，不能用磁盘长度推断已确认进度。
    virtual Result<ContentCheckpoint> checkpoint(const TransferFileKey&) = 0;

    /// 按内容标识读取连续块版本，结果只覆盖所请求的窗口。
    virtual Result<VersionWindow> versions(ContentId, VersionRange) = 0;
};

/// 限定句柄用途，恢复模式允许检查超过确认点的后缀。
enum class ContentAccess { Read,
                           Append,
                           Verify,
                           Recover };

/// 一次观察取得的主文件与两个尾槽的身份和大小。
struct ContentObservation {
    FileEvidence main;
    std::optional<FileEvidence> slotA{}, slotB{};
};

/// 按原文偏移访问内容，在句柄内部处理存储布局与逻辑字节的转换。
/// 每个句柄绑定一个磁盘线程和一个确认点。所有窗口、缓冲区只借用到当前调用返回。
class ContentFile {
public:
    virtual ~ContentFile() = default;

    /// 采集当前文件事实，供提交后核对或恢复复查。
    virtual ContentResult<ContentObservation> observe() = 0;

    /// 按原文偏移读取并校验对应块，输出仅在成功时可用。
    virtual ContentStatus read(UploadOffset, std::size_t count, const VersionWindow&, TransferBlock&) = 0;

    /// 将一个原文块写到指定的上传偏移。
    /// 追加时仅第一块可能需要旧尾版本。syncPatch 成功只表示可提交。
    virtual ContentStatus write(UploadOffset, const TransferBlock&) = 0;

    /// 将本轮追加写入同步到磁盘，返回待元数据事务确认的增量。
    /// 等待提交结果期间保留原句柄和独占资格，关闭句柄不得隐式确认数据。
    virtual ContentResult<ContentPatch> syncPatch(UploadGeneration) = 0;

    /// 落盘并同步封口信息，调用者还须提交相应的元数据。
    virtual ContentStatus sealAndSync(const Sha256&) = 0;

    /// 按已确认的进度整理临时文件和尾槽，并同步恢复结果。
    /// 重新打开时传入权威确认点。仅在已核实前缀后回退或删除废槽。
    virtual ContentStatus reconcileAndSync() = 0;
};

/// 标明清单项属于主文件还是某个临时尾槽。
struct ContentInventoryEntry {
    InventoryEntry entry;
    // A/B 只能与已识别的 TemporaryFile 配对，entry.size 仍是该文件的物理长度。
    TailSlot slot = TailSlot::None;
};

/// 管理内容文件及其尾槽，数据库确认由调用方另行完成。
class ContentFileStore {
public:
    virtual ~ContentFileStore() = default;

    /// 分批列出指定区域的文件和可识别的尾槽。
    virtual ContentResult<Page<ContentInventoryEntry, InventoryCursor>> contentInventory(
        InventoryArea, PageSize, std::optional<InventoryCursor>) = 0;

    /// 按登记的内容描述创建上传临时文件。
    virtual ContentStatus createContent(UploadId, const ContentDescriptor&) = 0;

    /// 按访问方式和确认点打开内容文件。
    /// Append 携带已确认尾版本，其他场合传空窗口。Recover 允许存在未确认后缀。
    virtual ContentResult<std::unique_ptr<ContentFile>> openContent(
        const TransferFileKey&, const ContentCheckpoint&, ContentAccess, const VersionWindow&) = 0;

    /// 将上传临时文件发布到指定对象位置。
    /// 调用方持有独占资格并已核对全文。恢复目标已存在时只补同步，不重新改名。
    virtual ContentStatus publishContent(UploadId, BlobId, const ContentCheckpoint&) = 0;

    /// 目标已存在时补齐发布同步，不再次移动文件。
    virtual ContentStatus syncPublishedContent(UploadId, BlobId, const ContentCheckpoint&) = 0;

    /// 按文件位置和预期内容描述清理磁盘文件。
    virtual ContentStatus removeContent(const TransferFileKey&, const ContentDescriptor&) = 0;
};

/// 借用实例使用权与保护对象创建文件适配器。
class ContentFileFactory {
public:
    virtual ~ContentFileFactory() = default;

    /// 为持锁的实例创建使用指定内容保护方式的文件存储。
    /// lease、protection 均由外层持有，必须晚于所有句柄及工厂实例释放。
    virtual ContentResult<std::unique_ptr<ContentFileStore>> open(
        const InstanceLease&, const ContentProtection&) = 0;
};
}  // namespace anof
