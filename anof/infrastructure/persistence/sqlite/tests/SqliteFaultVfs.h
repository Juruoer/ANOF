// 提供有作用域的 SQLite 日志写入与同步故障注入器。

#pragma once

#include <sqlite3.h>

namespace anof::infrastructure::sqlite::testing {

/// 为 SQLite 测试向下一次指定的 WAL 写入或同步注入故障。
/// 在单线程测试进程中临时替换默认 VFS，所有受测连接须先于本对象销毁。
/// 除指定的一次 WAL 故障外，I/O 均委派给本机真实 VFS。
class SqliteFaultVfs {
public:
    /// 选择本次拦截日志写入还是同步。
    enum class Failure { None,
                         WalWrite,
                         WalSync };
    /// 临时注册为默认文件系统，所有受测连接都要在此后打开。
    SqliteFaultVfs();
    /// 销毁时恢复原默认文件系统，不能仍有连接依赖包装对象。
    ~SqliteFaultVfs();
    SqliteFaultVfs(const SqliteFaultVfs&) = delete;
    SqliteFaultVfs& operator=(const SqliteFaultVfs&) = delete;
    /// 设置下一次故障并重置命中记录。
    void arm(Failure failure) {
        failure_ = failure;
        triggered_ = false;
    }
    bool triggered() const { return triggered_; }

private:
    struct File;
    static SqliteFaultVfs& owner(sqlite3_vfs* vfs);
    /// 取得实际处理文件操作的底层 VFS，返回值由原文件系统持有。
    static sqlite3_vfs* underlying(sqlite3_vfs* vfs);
    /// 通过底层 VFS 打开文件，包装文件操作以识别 WAL 写入与同步。
    static int open(sqlite3_vfs* vfs, const char* name, sqlite3_file* file, int flags, int* outFlags);
    /// 判断本次操作是否命中指定故障。命中后立即解除故障，避免干扰后续回滚。
    bool fail(Failure failure);
    sqlite3_vfs vfs_{};
    sqlite3_vfs* underlying_ = nullptr;
    Failure failure_ = Failure::None;
    bool triggered_ = false;
};

}  // namespace anof::infrastructure::sqlite::testing
