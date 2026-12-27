// 隔离维护操作依赖的系统调用，供局部故障测试替换。

#pragma once
#include <sys/types.h>

#include <memory>
namespace anof::infrastructure::system::maintenance {
/// 为单次维护提供文件读写、同步、截断和改名操作。默认调用 POSIX，测试可按操作注入故障。
class Io {
public:
    virtual ~Io() = default;
    /// 从当前位置读取一次，返回实际字节数，短读与中断由调用方处理。
    virtual ssize_t read(int, void*, std::size_t);
    /// 从当前位置写入一次，短写时由调用方继续写入剩余部分。
    virtual ssize_t write(int, const void*, std::size_t);
    /// 同步指定文件或目录的变更。
    virtual int sync(int);
    /// 将文件截断或扩展到指定的字节数。
    virtual int truncate(int, off_t);
    /// 在两个借用的目录间改名，禁止覆盖已有目标。
    virtual int rename(int, const char*, int, const char*);
};
}  // namespace anof::infrastructure::system::maintenance
