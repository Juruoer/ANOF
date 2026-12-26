#pragma once
#include <anof/core/Id.h>
#include <anof/domain/transfer/TransferValues.h>

#include <optional>
#include <vector>

namespace anof {
enum class ContentFormat : std::uint8_t { Plain = 0, XChaCha20Poly1305V1 = 1 };
struct ContentBinding {
    ContentFormat format = ContentFormat::Plain;
    std::optional<Sha256> keyId{};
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
using BlockVersion = std::array<std::uint8_t, kContentVersionBytes>;
enum class TailSlot : std::uint8_t { None, A, B };
struct ContentDescriptor {
    ContentId id;
    ContentFormat format;
    FileLength length;
};
struct ContentCheckpoint {
    ContentDescriptor content;
    UploadOffset confirmed;
    TailSlot slot;
    std::optional<Sha256> seal{};  // 已封口的原文摘要，空文件也有。
};
struct ContentLayout {
    ByteCount mainBytes, tailBytes;
    std::int64_t versions;
};
struct ContentCharge {
    ByteCount file, index, retained, reservation;
};
struct VersionRange {
    std::int64_t first;
    std::size_t count;
};
struct VersionWindow {
    ContentId id;
    std::int64_t first;
    std::vector<BlockVersion> versions;
};
struct ContentPatch {
    UploadGeneration expected;
    UploadOffset start, end;
    TailSlot slot;
    VersionWindow changed;
};
Result<ContentLayout> contentLayout(const ContentCheckpoint&);
Result<ContentCharge> contentCharge(ContentFormat, FileLength);
Result<VersionRange> contentRange(const ContentCheckpoint&, UploadOffset, std::size_t count);
Result<void> validateVersions(const ContentDescriptor&, VersionRange, const VersionWindow&);
Result<ContentCheckpoint> confirmContentPatch(const ContentCheckpoint&, UploadGeneration, const ContentPatch&);
Result<std::array<std::uint8_t, 32>> contentPrefix(const ContentDescriptor&);
Result<ByteCount> contentBlockPosition(const ContentDescriptor&, std::int64_t index);
Result<void> requireContentCapacity(ByteCount free, ByteCount unwritten, ByteCount reservation, ByteCount margin);
}  // namespace anof
