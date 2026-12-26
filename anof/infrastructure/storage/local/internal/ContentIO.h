#pragma once
#include <anof/infrastructure/storage/local/LocalContentFileStore.h>
#include <anof/infrastructure/storage/local/internal/FileOperations.h>

namespace anof::infrastructure::storage::detail {
class ContentIO : public TransferFileStore {
public:
    virtual FileResult<OwnedTransferFile> createPart(UploadId, TailSlot) = 0;
    virtual FileResult<OwnedTransferFile> openPart(const TransferFileKey&, bool, TailSlot) = 0;
    virtual FileStatus removePart(const TransferFileKey&, TailSlot) = 0;
    virtual FileStatus removeOldTail(TransferFileHandle&, UploadId, TailSlot) = 0;
    virtual FileStatus syncUploads() = 0;
    virtual FileStatus load(TransferFileHandle&, std::int64_t, unsigned char*, std::size_t) = 0;
    virtual FileStatus store(TransferFileHandle&, std::int64_t, const unsigned char*, std::size_t) = 0;
};
Result<std::unique_ptr<ContentFileFactory>> makeContentFactory(std::shared_ptr<FileOperations>);
}  // namespace anof::infrastructure::storage::detail
