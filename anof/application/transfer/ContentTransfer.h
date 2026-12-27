// 为传输执行器提供按原文偏移工作的文件接口，隐藏存储布局和版本索引。

#pragma once
#include <anof/application/ports/ContentPatchCleanup.h>

namespace anof {
/// 在磁盘线程读写上传内容、校验文件并发布下载所用的对象。每个线程独占一组依赖。
/// 断点续传按原文偏移定位。stat 返回逻辑长度，inventory 和文件证据保留物理长度。
class ContentTransfer final : public TransferFileStore {
public:
    ContentTransfer(std::unique_ptr<ContentFileStore>, std::unique_ptr<ContentIndex>, std::unique_ptr<TransferUtilities>);

    /// 仅为零进度且未封口的上传创建文件。
    FileResult<OwnedTransferFile> create(UploadId) override;

    /// 按文件键读取权威检查点并选择访问模式。
    FileResult<OwnedTransferFile> open(const TransferFileKey&, bool writable) override;

    /// 按用途打开内容句柄，追加时还需取得已确认尾块的版本。
    FileResult<OwnedTransferFile> openFor(const TransferFileKey&, ContentAccess);

    /// 返回已确认的原文长度，文件证据中的长度仍是物理字节。
    FileResult<TransferFileStat> stat(TransferFileHandle&) override;

    /// 按原文位置追加缓冲区中的有效数据，提交前还须同步。
    FileStatus write(TransferFileHandle&, UploadOffset, const TransferBlock&) override;

    /// 按原文区间取回对应版本并读取内容。
    FileStatus read(TransferFileHandle&, UploadOffset, std::size_t, TransferBlock&) override;

    /// 同步本次追加并返回候选增量，提交后仍要凭回执清理旧尾槽。
    FileResult<ContentPatch> syncPatch(TransferFileHandle&, UploadGeneration);

    /// 清理已确认分段替换下来的旧尾槽。
    /// 仅当确认事务明确成功时在原追加句柄上调用一次。即使清理失败也不能撤销已确认的进度。
    FileStatus finishPatch(TransferFileHandle&, const CommittedContentPatch&);

    /// 检查文件布局能否直接从已确认偏移继续追加。
    /// 仅用于启动时的 OPEN。存在额外主记录或槽时返回 false，由调用者完整恢复。
    FileResult<bool> checkOpenLayout(TransferFileHandle&, TransferBlock&);

    /// 按全文摘要封口并同步，持久化封口结果另行完成。
    FileStatus seal(TransferFileHandle&, const Sha256&);

    /// 此适配器拒绝脱离上传代次的普通同步，追加请用 syncPatch。
    FileStatus syncData(TransferFileHandle&) override;

    /// 截去未确认的尾部并同步文件。
    /// 仅允许回到句柄绑定的确认点，不能指定任意截断位置。
    FileStatus truncateAndSync(TransferFileHandle&, UploadOffset) override;

    /// 依据上传检查点把文件发布到指定对象位置。
    FileStatus publish(UploadId, BlobId) override;

    /// 补齐已发布文件的持久化步骤，供中断恢复使用。
    FileStatus syncPublication(UploadId, BlobId) override;

    /// 取得对应内容描述后移除文件并同步目录。
    FileStatus removeAndSync(const TransferFileKey&) override;
    FileResult<OwnedTransferHash> beginHash() override { return utilities_->beginHash(); }
    FileStatus updateHash(TransferHashState& h, const TransferBlock& b) override { return utilities_->updateHash(h, b); }
    FileResult<Sha256> finishHash(OwnedTransferHash h) override { return utilities_->finishHash(std::move(h)); }

    /// 逐页转换文件清单，拒绝无法归属到临时文件的尾槽。
    FileResult<Page<InventoryEntry, InventoryCursor>> inventory(InventoryArea, PageSize, std::optional<InventoryCursor>) override;
    FileResult<DiskCapacity> capacity() override { return utilities_->capacity(); }

private:
    std::unique_ptr<ContentFileStore> files_;
    std::unique_ptr<ContentIndex> index_;
    std::unique_ptr<TransferUtilities> utilities_;
};
}  // namespace anof
