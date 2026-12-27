// 为磁盘任务提供按类型化文件键执行的读写、哈希、发布和恢复操作。

#pragma once
#include <anof/core/Page.h>
#include <anof/domain/drive/Blob.h>
#include <anof/domain/transfer/Upload.h>

#include <memory>
#include <variant>

namespace anof {
/// 区分明确失败和可能已经改变文件的操作，后者需要复查磁盘事实。
enum class TransferFileError { NotFound,
                               AlreadyExists,
                               NoSpace,
                               Transient,
                               Integrity,
                               UnknownEffect };

/// UnknownEffect 包括 rename/unlink/同步结果不明；不能直接映射为已回滚。
template <typename T>
using FileResult = std::variant<T, TransferFileError>;

/// 无返回值文件操作的完成结果。
using FileStatus = FileResult<std::monostate>;

/// 按上传标识定位暂存数据。
struct TemporaryFile {
    UploadId id;
};

/// 按对象标识定位发布后的内容。
struct ObjectFile {
    BlobId id;
};

/// 限定可访问的文件种类，调用者无需拼接存储路径。
using TransferFileKey = std::variant<TemporaryFile, ObjectFile>;

/// 句柄由 unique_ptr 独占，不暴露 fd/path；只在有界 disk worker 使用，不跨并发任务共享。
class TransferFileHandle {
public:
    TransferFileHandle() = default;
    TransferFileHandle(const TransferFileHandle&) = delete;
    TransferFileHandle& operator=(const TransferFileHandle&) = delete;
    virtual ~TransferFileHandle() = default;
};

/// 独占打开文件的生命周期，释放句柄本身不能代替同步。
using OwnedTransferFile = std::unique_ptr<TransferFileHandle>;

/// 持有一次增量摘要计算的中间状态。
class TransferHashState {
public:
    TransferHashState() = default;
    TransferHashState(const TransferHashState&) = delete;
    TransferHashState& operator=(const TransferHashState&) = delete;
    virtual ~TransferHashState() = default;
};

/// 独占摘要上下文，交给结束操作后不能继续追加。
using OwnedTransferHash = std::unique_ptr<TransferHashState>;

/// 单次移交的数据缓冲区，仅前 size 字节有效。
struct TransferBlock {
    std::array<std::uint8_t, kTransferBlockBytes> bytes{};
    // 唯一缓冲所有权移交；有效内容为 [0,size)，构造输入必须检查 size<=capacity。
    std::size_t size = 0;
};

/// 将观察到的文件长度和对应文件身份一起返回。
struct TransferFileStat {
    ByteCount size;
    FileEvidence evidence{};
};

/// 同一卷的可用与总字节数，供计算磁盘保护余量。
struct DiskCapacity {
    ByteCount free;
    ByteCount volume;
};

/// 限定清点范围，避免混用暂存、对象和隔离区的续页位置。
enum class InventoryArea { Uploads,
                           Objects,
                           Quarantine };

/// 枚举路径不是 IO key；未知项原样保留，无法归属则拒绝启动。游标仅同一启动扫描使用。
struct InventoryEntry {
    std::string relativeName;
    std::optional<TransferFileKey> knownKey;
    ByteCount size;
    FileEvidence evidence{};
};

/// 由文件适配器解释的续页标记，调用方须原样传回。
struct InventoryCursor {
    std::string opaque;
};

/// 提供分块摘要和卷容量查询，调用方负责安排磁盘线程。
class TransferUtilities {
public:
    virtual ~TransferUtilities() = default;

    /// 创建新的摘要上下文，每个文件独立持有。
    virtual FileResult<OwnedTransferHash> beginHash() = 0;

    /// 将一个数据块并入当前文件的增量哈希状态。
    /// 每次只消费一个块；调度器负责顺序完整扫描，不在内部阻塞扫描整个文件。
    virtual FileStatus updateHash(TransferHashState&, const TransferBlock&) = 0;

    /// 消耗本次上下文，返回按追加顺序计算的最终摘要。
    virtual FileResult<Sha256> finishHash(OwnedTransferHash) = 0;

    /// 采样卷容量，返回后剩余空间仍可能变化。
    virtual FileResult<DiskCapacity> capacity() = 0;
};

/// 按类型化文件键执行阻塞磁盘操作，数据库状态由调用方另行确认。
class TransferFileStore : public TransferUtilities {
public:
    virtual ~TransferFileStore() = default;

    /// exclusive/no-follow；成功表示文件和父目录已同步。UnknownEffect 后先复核证据。
    virtual FileResult<OwnedTransferFile> create(UploadId) = 0;

    /// 按文件键打开上传临时文件或已发布对象，返回独占句柄。
    /// 所有打开检查普通文件、单链接、UID、目录和文件身份；object 请求 writable 必须拒绝。
    virtual FileResult<OwnedTransferFile> open(const TransferFileKey&, bool writable) = 0;

    /// 读取打开句柄对应的文件事实，不重新解析用户路径。
    virtual FileResult<TransferFileStat> stat(TransferFileHandle&) = 0;

    /// 单次<=64KiB，检查 offset+size/系统整数范围，内部处理 EINTR/短写；成功为整个块，失败允许存在未确认尾部。
    virtual FileStatus write(TransferFileHandle&, UploadOffset, const TransferBlock&) = 0;

    /// 填调用者唯一缓冲，不另分配第二块；读满 count，提前 EOF 为 Integrity。
    virtual FileStatus read(TransferFileHandle&, UploadOffset, std::size_t count, TransferBlock&) = 0;

    /// 使此前写入持久化，不能代替发布时的目录同步。
    virtual FileStatus syncData(TransferFileHandle&) = 0;

    /// 按确认位置截去后缀并同步，调用前须确认没有在途写入。
    virtual FileStatus truncateAndSync(TransferFileHandle&, UploadOffset) = 0;

    /// 同文件系统 no-replace，成功前同步源/目标及新分片目录；已存在不能认领。
    virtual FileStatus publish(UploadId, BlobId) = 0;

    /// 恢复已发生的 rename：要求源不存在、目标为安全对象，复核目录/文件身份，
    /// 同步对象数据及 uploads、目标分片、objects 目录。可重复；不创建/搬运/覆盖/删除。
    /// 源仍存在（含两者都有）或目标缺失为 Integrity；同步结果未知为 UnknownEffect。
    /// 调用方须依据持久化意图先完整核对长度/SHA-256，并持有独占资格至同步和提交结束。
    virtual FileStatus syncPublication(UploadId, BlobId) = 0;

    /// 已不存在也同步父目录；成功后 metadata 才能确认清理、释放 R。
    virtual FileStatus removeAndSync(const TransferFileKey&) = 0;

    /// 逐页枚举指定区域，保留无法解析为已知文件键的条目。
    virtual FileResult<Page<InventoryEntry, InventoryCursor>> inventory(InventoryArea, PageSize,
                                                                        std::optional<InventoryCursor>) = 0;
};
}  // namespace anof
