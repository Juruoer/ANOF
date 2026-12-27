// 为内容层开放主文件和双尾槽的底层访问，保留独立同步边界。

#pragma once
#include <anof/infrastructure/storage/local/LocalContentFileStore.h>
#include <anof/infrastructure/storage/local/internal/FileOperations.h>

namespace anof::infrastructure::storage::detail {
/// 为内容适配器提供主文件和上传尾槽的原始字节访问。
/// 创建或写入后由调用方同步文件和上传目录。清理旧槽时须用原句柄复核身份。
class ContentIO : public TransferFileStore {
public:
    /// 独占创建指定部分，返回的句柄尚未完成目录同步。
    virtual FileResult<OwnedTransferFile> createPart(UploadId, TailSlot) = 0;
    /// 打开指定部分，布尔值表示是否需要写权限。
    virtual FileResult<OwnedTransferFile> openPart(const TransferFileKey&, bool, TailSlot) = 0;
    /// 删除指定部分并补齐目录同步。
    virtual FileStatus removePart(const TransferFileKey&, TailSlot) = 0;
    /// 按仍持有的旧槽句柄核对身份后删除。
    virtual FileStatus removeOldTail(TransferFileHandle&, UploadId, TailSlot) = 0;
    /// 单独持久化上传目录项的变化。
    virtual FileStatus syncUploads() = 0;
    /// 从指定物理偏移读满缓冲区，长度以字节计。
    virtual FileStatus load(TransferFileHandle&, std::int64_t, unsigned char*, std::size_t) = 0;
    /// 从指定物理偏移写出全部字节，不隐含同步。
    virtual FileStatus store(TransferFileHandle&, std::int64_t, const unsigned char*, std::size_t) = 0;
};
/// 让新工厂共享指定操作表，供各测试独立控制故障。
Result<std::unique_ptr<ContentFileFactory>> makeContentFactory(std::shared_ptr<FileOperations>);
}  // namespace anof::infrastructure::storage::detail
