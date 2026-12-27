// 定义不可变内容引用、回收状态及内容不可用时必须保留的证据。

#pragma once
#include <anof/core/Clock.h>
#include <anof/core/Id.h>
#include <anof/domain/transfer/Content.h>

#include <optional>

namespace anof {
/// 描述文件节点引用的不可变内容，包括原文长度、摘要和存储格式。
/// 多个节点可以共享同一对象。存储位置只由服务生成的 BlobId 推导，移动节点不改变对象路径。
struct Blob {
    BlobId id;
    FileLength size;
    Sha256 sha256;
    ContentFormat format = ContentFormat::Plain;
    std::optional<ContentId> contentId{};

    /// 按对象标识生成分片相对路径，不依赖可变的用户文件名。
    std::string storageKey() const {
        auto text = id.toString();
        return "objects/" + text.substr(0, 2) + "/" + text;
    }
};

/// 内容描述与可变生命周期分离；下载只携带不可变描述，仓储持有完整记录。
enum class BlobState { Available = 0,
                       Deleting = 1,
                       Unavailable = 2 };

/// 保存一次观察得到的文件身份、长度和时间戳，供后续操作判断文件是否变化。
/// 保留实际长度，即使它已经超过允许上传的文件大小。
struct FileEvidence {
    std::uint64_t device, inode;
    ByteCount size;
    std::int64_t mtimeNs, ctimeNs;
};

/// 记录对象缺失、长度异常或摘要异常。
enum class UnavailableReason { Missing,
                               Length,
                               Hash };

/// 保存判定不可用时取得的文件事实，缺失文件没有可读摘要。
struct UnavailableEvidence {
    UnavailableReason reason;
    std::optional<FileEvidence> file;
    std::optional<Sha256> sha256;
};

/// 核对异常类别及其证据是否与对象声明相符。
Result<void> validateUnavailableEvidence(const UnavailableEvidence&, const Blob&);

/// 按不可用证据计算仍需保留的物理计费量。
Result<ByteCount> unavailableCharge(const Blob&, const UnavailableEvidence&);

/// 跟踪一个内容对象的存储状态、计费量及不可用证据，供下载检查和后台回收使用。
/// chargedBytes 计入实例预算，不能从原文大小直接推断。内容不可用时保留异常证据，不能自动回收。
struct BlobRecord {
    Blob content;
    BlobState state;
    UtcTime createdAt;
    UtcTime updatedAt;
    Revision revision;
    std::optional<UtcTime> unreferencedAt;
    std::optional<UtcTime> deleteStartedAt;
    ByteCount chargedBytes;
    std::optional<UnavailableEvidence> unavailable;
};

/// 按失去引用的时间和对象标识继续扫描。
struct BlobGcPosition {
    UtcTime unreferencedAt;
    BlobId id;
};
inline constexpr std::int64_t kBlobGraceSeconds = 86400;

/// 核对状态、时间、计费和不可用证据间的约束。
Result<void> validateBlobRecord(const BlobRecord&);

/// 计算最后引用消失后宽限期的结束时刻。
Result<UtcTime> blobGcDeadline(UtcTime unreferencedAt);

/// 结合当前引用与宽限期判断能否回收，实际标记前仍需复核。
bool blobGcEligible(const BlobRecord&, UtcTime now, bool nodeReference, bool uploadReference) noexcept;
}  // namespace anof
