// 隔离定位读写与目录操作，允许逐仓储注入局部故障。

#pragma once
#include <anof/infrastructure/storage/local/LocalTransferFileStore.h>
#include <sys/types.h>
namespace anof::infrastructure::storage::detail {
/// 为文件仓储提供定位读写、同步和发布操作。默认调用 POSIX，测试可对单个仓储注入故障。
class FileOperations {
public:
    virtual ~FileOperations() = default;
    /// 从指定字节偏移读取一次，允许短读且不改变共享文件偏移。
    virtual ssize_t read(int, void*, std::size_t, off_t);
    /// 从指定字节偏移写入一次，允许短写且不隐含同步。
    virtual ssize_t write(int, const void*, std::size_t, off_t);
    /// 按 data 选择仅同步数据或同步完整文件属性。
    virtual int sync(int, bool data);
    /// 将文件长度调整到指定字节数，不隐含同步。
    virtual int truncate(int, off_t);
    /// 在两个目录间不覆盖地改名，目录同步由调用者完成。
    virtual int publish(int, const char*, int, const char*);
    /// 相对目录描述符删除指定名称，目录同步由调用者完成。
    virtual int remove(int, const char*);
};
/// 在受控根下打开底层仓储，并共享本次注入的操作表。
FileResult<std::unique_ptr<TransferFileStore>> openLocalTransferFileStore(
    const std::filesystem::path&, std::shared_ptr<FileOperations>);
}  // namespace anof::infrastructure::storage::detail
