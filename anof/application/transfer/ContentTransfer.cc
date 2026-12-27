#include <anof/application/transfer/ContentTransfer.h>

#include <stdexcept>

namespace anof {
namespace {
/// 保存打开时的确认点和对应文件句柄，读取期间不能改用另一个任务的版本窗口。
struct Handle final : TransferFileHandle {
    ContentCheckpoint point;
    std::unique_ptr<ContentFile> stream;
    Handle(ContentCheckpoint p, std::unique_ptr<ContentFile> f) : point(p), stream(std::move(f)) {}
};
using Failure = TransferFileError;

/// 索引明确报告可重试时才允许重试，其余错误均不能作为可继续读取的依据。
Failure failure(Error e) {
    return e.code == ErrorCode::Retryable ? Failure::Transient : Failure::Integrity;
}

/// 保留调用者能处理的文件错误。绑定或内容验证失败统一阻止继续传输。
template <class T>
FileResult<T> translate(ContentResult<T> result) {
    if (auto* value = std::get_if<T>(&result)) return std::move(*value);
    switch (std::get<ContentError>(result)) {
    case ContentError::NotFound:
        return Failure::NotFound;
    case ContentError::AlreadyExists:
        return Failure::AlreadyExists;
    case ContentError::NoSpace:
        return Failure::NoSpace;
    case ContentError::Transient:
        return Failure::Transient;
    case ContentError::UnknownEffect:
        return Failure::UnknownEffect;
    default:
        return Failure::Integrity;
    }
}
}  // namespace

ContentTransfer::ContentTransfer(std::unique_ptr<ContentFileStore> files, std::unique_ptr<ContentIndex> index,
                                 std::unique_ptr<TransferUtilities> utilities)
    : files_(std::move(files)), index_(std::move(index)), utilities_(std::move(utilities)) {
    if (!files_ || !index_ || !utilities_) throw std::invalid_argument("Incomplete content dependencies");
}

FileResult<OwnedTransferFile> ContentTransfer::create(UploadId id) {
    auto p = index_->checkpoint(TemporaryFile{ id });
    if (!p) return failure(p.error());
    if (p.value().confirmed.value() || p.value().seal) return Failure::Integrity;
    auto created = translate(files_->createContent(id, p.value().content));
    if (auto* error = std::get_if<Failure>(&created)) return *error;
    return openFor(TemporaryFile{ id }, ContentAccess::Read);
}
FileResult<OwnedTransferFile> ContentTransfer::open(const TransferFileKey& key, bool writable) {
    return openFor(key, writable ? ContentAccess::Append : ContentAccess::Read);
}
FileResult<OwnedTransferFile> ContentTransfer::openFor(const TransferFileKey& key, ContentAccess mode) {
    auto p = index_->checkpoint(key);
    if (!p) return failure(p.error());
    const auto& point = p.value();
    auto layout = contentLayout(point);
    if (!layout) return Failure::Integrity;
    VersionWindow tail{ point.content.id, 0, {} };
    // 续写只会覆盖尚未填满的最后一块。先取已提交版本，避免把未确认的另一个槽当作前缀。
    if (mode == ContentAccess::Append && point.slot != TailSlot::None) {
        auto window = index_->versions(point.content.id, { layout.value().versions - 1, 1 });
        if (!window) return failure(window.error());
        tail = std::move(window).value();
    }
    auto stream = translate(files_->openContent(key, point, mode, tail));
    if (auto* error = std::get_if<Failure>(&stream)) return *error;
    auto& file = std::get<0>(stream);
    if (!file || (mode == ContentAccess::Append && !dynamic_cast<ContentAppendFile*>(file.get())))
        return Failure::Integrity;
    return OwnedTransferFile(new Handle(point, std::move(file)));
}
FileResult<TransferFileStat> ContentTransfer::stat(TransferFileHandle& file) {
    auto& h = dynamic_cast<Handle&>(file);
    auto observed = translate(h.stream->observe());
    if (auto* error = std::get_if<Failure>(&observed)) return *error;
    return TransferFileStat{ ByteCount::from(h.point.confirmed.value()).value(), std::get<0>(observed).main };
}
FileStatus ContentTransfer::read(TransferFileHandle& file, UploadOffset at, std::size_t count, TransferBlock& block) {
    block.size = 0;
    auto& h = dynamic_cast<Handle&>(file);
    // 读取可能从块中间开始，版本范围要覆盖两端涉及的整块，不能只按请求长度取整。
    auto range = contentRange(h.point, at, count);
    if (!range) return Failure::Integrity;
    VersionWindow window{ h.point.content.id, 0, {} };
    if (range.value().count) {
        auto versions = index_->versions(window.id, range.value());
        if (!versions) return failure(versions.error());
        window = std::move(versions).value();
    }
    return translate(h.stream->read(at, count, window, block));
}
FileStatus ContentTransfer::write(TransferFileHandle& file, UploadOffset at, const TransferBlock& block) {
    return translate(dynamic_cast<Handle&>(file).stream->write(at, block));
}
FileResult<ContentPatch> ContentTransfer::syncPatch(TransferFileHandle& file, UploadGeneration generation) {
    return translate(dynamic_cast<Handle&>(file).stream->syncPatch(generation));
}
FileStatus ContentTransfer::finishPatch(TransferFileHandle& file, const CommittedContentPatch& receipt) {
    auto& h = dynamic_cast<Handle&>(file);
    auto* append = dynamic_cast<ContentAppendFile*>(h.stream.get());
    if (!append) return Failure::Integrity;
    return translate(append->finishCommittedPatch(receipt));
}
FileResult<bool> ContentTransfer::checkOpenLayout(TransferFileHandle& file, TransferBlock& block) {
    auto& h = dynamic_cast<Handle&>(file);
    auto layout = contentLayout(h.point);
    if (!layout || h.point.seal) return Failure::Integrity;
    const auto observed = translate(h.stream->observe());
    if (auto* error = std::get_if<Failure>(&observed)) return *error;
    const auto& files = std::get<0>(observed);
    if (files.main.size != layout.value().mainBytes ||
        files.slotA.has_value() != (h.point.slot == TailSlot::A) ||
        files.slotB.has_value() != (h.point.slot == TailSlot::B)) return false;
    if (h.point.slot != TailSlot::None) {
        const auto count = h.point.confirmed.value() % kContentBlockBytes;
        const auto at = UploadOffset::from(h.point.confirmed.value() - count).value();
        auto checked = read(file, at, static_cast<std::size_t>(count), block);
        if (auto* error = std::get_if<Failure>(&checked)) return *error;
    }
    return true;
}
FileStatus ContentTransfer::seal(TransferFileHandle& file, const Sha256& digest) {
    return translate(dynamic_cast<Handle&>(file).stream->sealAndSync(digest));
}
// 内容提交必须提供代次，禁止用裸同步代替。
FileStatus ContentTransfer::syncData(TransferFileHandle&) { return Failure::Integrity; }
FileStatus ContentTransfer::truncateAndSync(TransferFileHandle& file, UploadOffset offset) {
    auto& h = dynamic_cast<Handle&>(file);
    if (h.point.confirmed != offset) return Failure::Integrity;
    return translate(h.stream->reconcileAndSync());
}
FileStatus ContentTransfer::publish(UploadId id, BlobId blob) {
    auto p = index_->checkpoint(TemporaryFile{ id });
    if (!p) return failure(p.error());
    return translate(files_->publishContent(id, blob, p.value()));
}
FileStatus ContentTransfer::syncPublication(UploadId id, BlobId blob) {
    auto p = index_->checkpoint(TemporaryFile{ id });
    if (!p) return failure(p.error());
    return translate(files_->syncPublishedContent(id, blob, p.value()));
}
FileStatus ContentTransfer::removeAndSync(const TransferFileKey& key) {
    auto p = index_->checkpoint(key);
    if (!p) return failure(p.error());
    return translate(files_->removeContent(key, p.value().content));
}
FileResult<Page<InventoryEntry, InventoryCursor>> ContentTransfer::inventory(
    InventoryArea area, PageSize size, std::optional<InventoryCursor> after) {
    auto page = translate(files_->contentInventory(area, size, std::move(after)));
    if (auto* error = std::get_if<Failure>(&page)) return *error;
    Page<InventoryEntry, InventoryCursor> out;
    out.next = std::move(std::get<0>(page).next);
    for (auto& item : std::get<0>(page).items) {
        if (item.slot != TailSlot::None && (!item.entry.knownKey ||
                                            !std::holds_alternative<TemporaryFile>(*item.entry.knownKey))) return Failure::Integrity;
        out.items.push_back(std::move(item.entry));
    }
    return out;
}
}  // namespace anof
