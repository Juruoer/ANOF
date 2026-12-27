#include <anof/domain/transfer/Content.h>

#include <algorithm>
#include <limits>

namespace anof {
namespace {
constexpr auto block = kContentBlockBytes;
constexpr auto record = kContentRecordOverhead;
constexpr auto fixed = kContentHeaderBytes + kContentSealBytes;
constexpr std::int64_t blocks(std::int64_t n) { return n / block + (n % block != 0); }
// 即使按每个字节占一条记录估算，文件、索引和旧尾槽之和也可用有符号 64 位表示。
static_assert(kMaxFileBytes < (std::numeric_limits<std::int64_t>::max() - fixed - block - record) /
                                  (1 + record + kContentVersionBytes));
ByteCount bytes(std::int64_t n) { return ByteCount::from(n).value(); }
}  // namespace
Result<ContentCharge> contentCharge(ContentFormat format, FileLength length) {
    const auto n = length.value();
    if (format == ContentFormat::Plain) return ContentCharge{ bytes(n), {}, bytes(n), bytes(n) };
    if (format != ContentFormat::XChaCha20Poly1305V1) return ErrorCode::InvalidArgument;
    const auto file = fixed + n + blocks(n) * record;
    const auto index = blocks(n) * kContentVersionBytes;
    // 旧尾块必须既未填满，又至少留一个原文字节可续写。空文件和单字节文件无需备用槽。
    const auto spare = n <= 1 ? 0 : record + std::min(block - 1, n - 1);
    return ContentCharge{ bytes(file), bytes(index), bytes(file + index), bytes(file + index + spare) };
}
Result<ContentLayout> contentLayout(const ContentCheckpoint& p) {
    const auto n = p.content.length.value(), d = p.confirmed.value();
    if (d > n || (p.seal && d != n)) return ErrorCode::IntegrityError;
    if (p.content.format == ContentFormat::Plain) {
        if (p.slot != TailSlot::None) return ErrorCode::IntegrityError;
        return ContentLayout{ bytes(d), {}, 0 };
    }
    if (p.content.format != ContentFormat::XChaCha20Poly1305V1) return ErrorCode::IntegrityError;
    // 传完后最后一个短块也进入主文件。即使还未封口，也不能把它继续算在尾槽里。
    const auto tail = d < n ? d % block : 0;
    if (tail ? (p.slot != TailSlot::A && p.slot != TailSlot::B) : p.slot != TailSlot::None)
        return ErrorCode::IntegrityError;
    const auto main = kContentHeaderBytes + d - tail + blocks(d - tail) * record + (p.seal ? kContentSealBytes : 0);
    return ContentLayout{ bytes(main), bytes(tail ? tail + record : 0), blocks(d) };
}
Result<ByteCount> contentBlockPosition(const ContentDescriptor& c, std::int64_t index) {
    if (c.format != ContentFormat::XChaCha20Poly1305V1 || index < 0 || index >= blocks(c.length.value()))
        return ErrorCode::InvalidArgument;
    return bytes(kContentHeaderBytes + index * (block + record));
}
Result<VersionRange> contentRange(const ContentCheckpoint& p, UploadOffset start, std::size_t count) {
    if (!contentLayout(p)) return ErrorCode::IntegrityError;
    if (count > kTransferBlockBytes || start.value() > p.confirmed.value() ||
        static_cast<std::int64_t>(count) > p.confirmed.value() - start.value()) return ErrorCode::InvalidArgument;
    if (!count || p.content.format == ContentFormat::Plain) return VersionRange{};
    // 只读一个字节也需要认证它所在的整块。首块向下取整，右端按开区间向上取整。
    const auto first = start.value() / block;
    return VersionRange{ first, static_cast<std::size_t>(blocks(start.value() + static_cast<std::int64_t>(count)) - first) };
}
Result<void> validateVersions(const ContentDescriptor& c, VersionRange range, const VersionWindow& window) {
    if (window.id != c.id || window.first != range.first || window.versions.size() != range.count ||
        range.count > kContentWindowLimit || range.first < 0) return ErrorCode::IntegrityError;
    if (range.count == 0) {
        if (range.first != 0 || !contentCharge(c.format, c.length)) return ErrorCode::IntegrityError;
    } else if (c.format != ContentFormat::XChaCha20Poly1305V1 ||
               range.first > blocks(c.length.value()) - static_cast<std::int64_t>(range.count)) {
        return ErrorCode::IntegrityError;
    }
    return {};
}
Result<ContentCheckpoint> confirmContentPatch(const ContentCheckpoint& old, UploadGeneration generation, const ContentPatch& patch) {
    if (!contentLayout(old)) return ErrorCode::IntegrityError;
    if (old.seal || old.confirmed != patch.start || generation != patch.expected) return ErrorCode::Conflict;
    const auto start = patch.start.value(), end = patch.end.value();
    if (end <= start || end > old.content.length.value() || end - start > kMaxPatchBytes) return ErrorCode::InvalidArgument;
    ContentCheckpoint next{ old.content, patch.end, patch.slot };
    if (!contentLayout(next)) return ErrorCode::IntegrityError;
    // 新尾块不能覆盖旧检查点仍引用的槽，否则确认事务回滚后将失去可恢复的前缀。
    if (patch.slot != TailSlot::None && patch.slot != (old.slot == TailSlot::A ? TailSlot::B : TailSlot::A))
        return ErrorCode::IntegrityError;
    VersionRange changed{};
    if (old.content.format != ContentFormat::Plain)
        changed = { start / block, static_cast<std::size_t>(blocks(end) - start / block) };
    if (!validateVersions(old.content, changed, patch.changed)) return ErrorCode::IntegrityError;
    return next;
}
Result<std::array<std::uint8_t, 32>> contentPrefix(const ContentDescriptor& c) {
    if (c.format != ContentFormat::XChaCha20Poly1305V1) return ErrorCode::InvalidArgument;
    std::array<std::uint8_t, 32> out{ 'A', 'N', 'O', 'F', 'E', 'N', 'C', 1 };
    std::copy(c.id.bytes().begin(), c.id.bytes().end(), out.begin() + 8);
    auto n = c.length.value();
    for (std::size_t i = 24; i < out.size(); ++i, n >>= 8) out[i] = static_cast<std::uint8_t>(n);
    return out;
}
Result<void> requireContentCapacity(ByteCount free, ByteCount unwritten, ByteCount reservation, ByteCount margin) {
    auto left = free.value();
    // 逐项扣减而不先求总和，避免几个本身合法的字节数相加时溢出。
    for (auto amount : { unwritten, reservation, margin }) {
        if (amount.value() > left) return ErrorCode::StorageFull;
        left -= amount.value();
    }
    return {};
}
}  // namespace anof
