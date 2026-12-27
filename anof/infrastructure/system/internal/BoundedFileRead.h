// 为配置和实例标记提供不接管描述符的有界读取。

#pragma once

#include <anof/core/Result.h>
#include <sys/types.h>

#include <cstddef>
#include <functional>
#include <string>

namespace anof::infrastructure::system::detail {

/// 按 read 的返回约定同步读入至多指定数量的字节，负值通过 errno 指示原因。
using FileReader = std::function<ssize_t(int, void*, std::size_t)>;
/// 借用已打开的普通文件，从当前位置读到末尾。上限最多 64 KiB，文件超限返回 oversized。
Result<std::string> readBoundedFile(int fd, std::size_t limit, ErrorCode oversized);
/// 用指定的读取函数有界读取文件，便于模拟短读、文件增长和错误。回调只在本次调用中使用。
Result<std::string> readBoundedFileWith(int fd, std::size_t limit, ErrorCode oversized, const FileReader& read);

}  // namespace anof::infrastructure::system::detail
