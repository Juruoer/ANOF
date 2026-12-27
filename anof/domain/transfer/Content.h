// 描述内容身份、已确认的原文前缀、加密块版本和存储计量，供上传与恢复共用。

#pragma once
#include <anof/core/Id.h>
#include <anof/domain/transfer/TransferValues.h>

#include <optional>
#include <vector>

namespace anof {
/// 规定磁盘记录的解释方式，读取时须与实例配置一致。
enum class ContentFormat : std::uint8_t { Plain = 0,
                                          XChaCha20Poly1305V1 = 1 };

/// 将内容格式绑定到实例密钥标识，不包含密钥材料。
struct ContentBinding {
    ContentFormat format = ContentFormat::Plain;
    std::optional<Sha256> keyId{};

    /// 明文不能指定密钥，加密格式必须有密钥标识。
    bool valid() const noexcept {
        return format == ContentFormat::Plain ? !keyId : format == ContentFormat::XChaCha20Poly1305V1 && keyId.has_value();
    }
    friend bool operator==(const ContentBinding& a, const ContentBinding& b) {
        return a.format == b.format && a.keyId == b.keyId;
    }
};
inline constexpr std::int64_t kContentBlockBytes = 32768, kContentHeaderBytes = 104, kContentSealBytes = 72,
                              kContentRecordOverhead = 40, kContentVersionBytes = 24;
inline constexpr std::size_t kContentWindowLimit = kMaxPatchBytes / kContentBlockBytes + 1;

/// 标识一个块的具体写入版本，重写同一位置时也要区分。
using BlockVersion = std::array<std::uint8_t, kContentVersionBytes>;

/// 指出当前检查点引用的尾部，未引用的槽不能用作恢复依据。
enum class TailSlot : std::uint8_t { None,
                                     A,
                                     B };

/// 绑定内容身份、格式与原文总长，上传进度另由检查点描述。
struct ContentDescriptor {
    ContentId id;
    ContentFormat format;
    FileLength length;
};

/// confirmed 是下一次写入的原文偏移。只有加密内容尚未传完且停在块中间时才有有效尾槽。
/// 最后一块即使不足整块也写入主文件，传完和确认封口是两个时刻。
struct ContentCheckpoint {
    ContentDescriptor content;
    UploadOffset confirmed;
    TailSlot slot;
    std::optional<Sha256> seal{};  // 已封口的原文摘要，空文件也有。
};

/// 按检查点推导的主文件及尾部长度和版本条数。
struct ContentLayout {
    ByteCount mainBytes, tailBytes;
    std::int64_t versions;
};

/// file 和 index 分别计文件及版本索引，retained 是两者之和。
/// 上传期间的 reservation 还覆盖切换尾槽时可能同时存在的旧记录。
struct ContentCharge {
    ByteCount file, index, retained, reservation;
};

/// 待读取的连续块范围，first 是首块索引，count 是块数。
struct VersionRange {
    std::int64_t first;
    std::size_t count;
};

/// 携带指定内容从 first 开始的一段连续块版本。
struct VersionWindow {
    ContentId id;
    std::int64_t first;
    std::vector<BlockVersion> versions;
};

/// 磁盘同步后待确认的原文区间 [start, end)。首块可能替换上一次提交的半块版本。
struct ContentPatch {
    UploadGeneration expected;
    UploadOffset start, end;
    TailSlot slot;
    VersionWindow changed;
};

/// 计算已确认前缀应有的布局，不探测磁盘文件。
Result<ContentLayout> contentLayout(const ContentCheckpoint&);

/// 按格式和原文长度估算传输预留与发布后的保留量。
Result<ContentCharge> contentCharge(ContentFormat, FileLength);

/// 将原文读取区间转换为需要校验的块范围。
Result<VersionRange> contentRange(const ContentCheckpoint&, UploadOffset, std::size_t count);

/// 核对窗口所属内容、起点和覆盖长度，防止混用其他读取的版本。
Result<void> validateVersions(const ContentDescriptor&, VersionRange, const VersionWindow&);

/// 校验代次、连续性和版本窗口，返回候选检查点。调用者还须在同一事务内保存它和上传进度。
Result<ContentCheckpoint> confirmContentPatch(const ContentCheckpoint&, UploadGeneration, const ContentPatch&);

/// 为加密内容编码格式、内容标识和原文长度，明文格式不使用此前缀。
Result<std::array<std::uint8_t, 32>> contentPrefix(const ContentDescriptor&);

/// 将块索引换算为主文件中的物理位置。
Result<ByteCount> contentBlockPosition(const ContentDescriptor&, std::int64_t index);

/// 考虑未落盘承诺和安全余量后，判断剩余空间是否足够接纳新预留。
Result<void> requireContentCapacity(ByteCount free, ByteCount unwritten, ByteCount reservation, ByteCount margin);
}  // namespace anof
