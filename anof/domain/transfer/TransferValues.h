// 定义文件长度、偏移、传输代次和摘要，以及范围与磁盘余量计算接口。

#pragma once

#include <anof/core/Quantity.h>

#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <type_traits>

namespace anof {
inline constexpr std::int64_t kMaxFileBytes = 1099511627776;
inline constexpr std::size_t kTransferBlockBytes = 64 * 1024;
inline constexpr std::int64_t kMaxPatchBytes = 8 * 1024 * 1024;

/// 文件原文的总字节数，不能用加密后的物理长度替代。
using FileLength = Quantity<struct FileLengthTag, 0, kMaxFileBytes>;

/// 以原文字节为单位定位续传或下载的起点。
using UploadOffset = Quantity<struct UploadOffsetTag>;

/// 标识上传状态的代次，供异步工作提交前复核。
using UploadGeneration = Quantity<struct UploadGenerationTag, 1>;

/// 按卷总容量预留安全空间的百分比。
using SafetyPercent = Quantity<struct SafetyPercentTag, 0, 100>;

/// 保存固定长度摘要，文字形式只用于输入输出。
class Sha256 {
public:
    explicit Sha256(std::array<std::uint8_t, 32> bytes) : bytes_(bytes) {}

    /// 从十六进制文本解析完整摘要，格式错误时拒绝。
    static Result<Sha256> parse(std::string_view lowercaseHex);

    /// 将二进制摘要转换为十六进制文本。
    std::string toString() const;
    const std::array<std::uint8_t, 32>& bytes() const noexcept { return bytes_; }
    friend bool operator==(const Sha256& a, const Sha256& b) { return a.bytes_ == b.bytes_; }
    friend bool operator!=(const Sha256& a, const Sha256& b) { return !(a == b); }

private:
    std::array<std::uint8_t, 32> bytes_;
};

/// wire 的规范十进制：无符号、无空白、无前导零。HTTP Content-Length 由 transport 单独解析。
Result<ByteCount> parseTransferDecimal(std::string_view);

/// 检查本次追加范围并返回结束偏移，避免越界加法。
Result<UploadOffset> checkedUploadEnd(FileLength, UploadOffset, ByteCount count);

/// 适配器用于 size_t/off_t 等目标类型；领域层不包含 POSIX 类型。
template <typename Integer>
Result<Integer> checkedTransferInteger(ByteCount value) {
    static_assert(std::is_integral_v<Integer> && !std::is_same_v<Integer, bool>);
    if (static_cast<std::uintmax_t>(value.value()) >
        static_cast<std::uintmax_t>(std::numeric_limits<Integer>::max())) return ErrorCode::InvalidArgument;
    return static_cast<Integer>(value.value());
}

/// 约定磁盘安全余量的固定值与比例。
struct DiskSafetyPolicy {
    ByteCount minimum = ByteCount::from(1073741824).value();
    SafetyPercent percent = SafetyPercent::from(5).value();
};

/// 按卷容量和策略计算应保留的安全字节数。
Result<ByteCount> diskSafetyMargin(ByteCount volumeBytes, const DiskSafetyPolicy&);

/// 检查新增写入能否在保留磁盘安全余量的前提下完成。
Result<void> requireDiskCapacity(ByteCount free, ByteCount unwritten, FileLength incoming, ByteCount margin);
}  // namespace anof
