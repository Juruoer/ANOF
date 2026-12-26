#pragma once
#include <anof/application/ports/ContentPatchCleanup.h>

namespace anof {
// 一个磁盘线程独占一组依赖。stat 返回逻辑长度，inventory 和文件证据保留物理长度。
class ContentTransfer final : public TransferFileStore {
public:
    ContentTransfer(std::unique_ptr<ContentFileStore>, std::unique_ptr<ContentIndex>, std::unique_ptr<TransferUtilities>);
    FileResult<OwnedTransferFile> create(UploadId) override;
    FileResult<OwnedTransferFile> open(const TransferFileKey&, bool writable) override;
    FileResult<OwnedTransferFile> openFor(const TransferFileKey&, ContentAccess);
    FileResult<TransferFileStat> stat(TransferFileHandle&) override;
    FileStatus write(TransferFileHandle&, UploadOffset, const TransferBlock&) override;
    FileStatus read(TransferFileHandle&, UploadOffset, std::size_t, TransferBlock&) override;
    FileResult<ContentPatch> syncPatch(TransferFileHandle&, UploadGeneration);
    FileStatus finishPatch(TransferFileHandle&, const CommittedContentPatch&);
    // 仅用于启动时的 OPEN。存在额外主记录或槽时返回 false，由调用者完整恢复。
    FileResult<bool> checkOpenLayout(TransferFileHandle&, TransferBlock&);
    FileStatus seal(TransferFileHandle&, const Sha256&);
    FileStatus syncData(TransferFileHandle&) override;
    FileStatus truncateAndSync(TransferFileHandle&, UploadOffset) override;
    FileStatus publish(UploadId, BlobId) override;
    FileStatus syncPublication(UploadId, BlobId) override;
    FileStatus removeAndSync(const TransferFileKey&) override;
    FileResult<OwnedTransferHash> beginHash() override { return utilities_->beginHash(); }
    FileStatus updateHash(TransferHashState& h, const TransferBlock& b) override { return utilities_->updateHash(h, b); }
    FileResult<Sha256> finishHash(OwnedTransferHash h) override { return utilities_->finishHash(std::move(h)); }
    FileResult<Page<InventoryEntry, InventoryCursor>> inventory(InventoryArea, PageSize, std::optional<InventoryCursor>) override;
    FileResult<DiskCapacity> capacity() override { return utilities_->capacity(); }

private:
    std::unique_ptr<ContentFileStore> files_;
    std::unique_ptr<ContentIndex> index_;
    std::unique_ptr<TransferUtilities> utilities_;
};
}  // namespace anof
