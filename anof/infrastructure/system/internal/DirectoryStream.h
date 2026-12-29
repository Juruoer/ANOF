// 为离线遍历复制目录描述符，原目录仍由调用方持有。
#pragma once

#include <dirent.h>
#include <unistd.h>

#include <cerrno>

namespace anof::infrastructure::system::detail {
/// 用副本打开目录流。成功后由调用方 closedir，失败时保留失败操作的 errno。
/// 两个操作只在调用期间使用，供单次故障注入。副本与原描述符共享枚举位置。
inline DIR* openDirectoryStream(int directory, int (*copy)(int) = ::dup, DIR* (*openStream)(int) = ::fdopendir) {
    int fd = copy(directory);
    if (fd < 0) return nullptr;
    DIR* stream = openStream(fd);
    if (!stream) {
        // 只有成功的 fdopendir 才接管副本。close 不重试，避免误关已复用的编号。
        const int error = errno;
        ::close(fd);
        errno = error;
    }
    return stream;
}
}  // namespace anof::infrastructure::system::detail
