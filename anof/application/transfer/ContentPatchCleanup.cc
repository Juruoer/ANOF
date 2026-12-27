#include <anof/application/ports/ContentPatchCleanup.h>

namespace anof {
namespace {
/// 文件名相同不足以证明内容没变，还要核对同步时的设备、文件身份、大小与时间。
bool sameFile(const FileEvidence& a, const FileEvidence& b) {
    return a.device == b.device && a.inode == b.inode && a.size == b.size &&
           a.mtimeNs == b.mtimeNs && a.ctimeNs == b.ctimeNs;
}

/// 只接受同一设备上的不同文件，避免把主文件或有效槽的硬链接当作废槽。
bool distinct(const FileEvidence& a, const FileEvidence& b) {
    return a.device == b.device && a.inode != b.inode;
}

/// 核对尾槽在同步后是否保持原状，预期长度为零时两次观察都必须确认它不存在。
bool sameSlot(const std::optional<FileEvidence>& synced, const std::optional<FileEvidence>& current,
              ByteCount expected) {
    if (!expected.value()) return !synced && !current;
    return synced && current && current->size == expected && sameFile(*synced, *current);
}
}  // namespace

ContentResult<TailSlot> SyncedContentPatch::consume(const CommittedContentPatch& receipt, const ContentObservation& current) {
    if (consumed_) return ContentError::Integrity;
    // 核对失败同样耗尽本次机会，避免文件变化后再次拿同一份回执尝试清理。
    consumed_ = true;
    const auto generation = candidate_.expected.add(1);
    const auto next = confirmContentPatch(before_, candidate_.expected, candidate_);
    if (!next || !generation || receipt.upload != upload_ || receipt.generation != generation.value())
        return ContentError::Integrity;

    const auto& p = receipt.point;
    if (p.content.id != before_.content.id || p.content.format != before_.content.format ||
        p.content.length != before_.content.length || p.confirmed != next.value().confirmed ||
        p.slot != next.value().slot || p.seal || receipt.changed.id != candidate_.changed.id ||
        receipt.changed.first != candidate_.changed.first || receipt.changed.versions != candidate_.changed.versions)
        return ContentError::Integrity;

    const auto oldLayout = contentLayout(before_);
    const auto layout = contentLayout(p);
    if (!oldLayout || !layout || current.main.size != layout.value().mainBytes ||
        !sameFile(synced_.main, current.main)) return ContentError::Integrity;
    // 旧槽尚未回收，新槽可能不存在（恰好写满块或到达文件末尾）。
    auto expected = [&](TailSlot slot) {
        if (slot == before_.slot) return oldLayout.value().tailBytes;
        if (slot == p.slot) return layout.value().tailBytes;
        return ByteCount{};
    };
    if (!sameSlot(synced_.slotA, current.slotA, expected(TailSlot::A)) ||
        !sameSlot(synced_.slotB, current.slotB, expected(TailSlot::B)) ||
        (current.slotA && !distinct(current.main, *current.slotA)) ||
        (current.slotB && !distinct(current.main, *current.slotB)) ||
        (current.slotA && current.slotB && !distinct(*current.slotA, *current.slotB)))
        return ContentError::Integrity;
    return before_.slot;
}
}  // namespace anof
