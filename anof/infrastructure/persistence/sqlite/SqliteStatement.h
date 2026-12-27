// 为 SQLite 仓储提供单次执行的语句和受检的列读取。

#pragma once

#include <anof/infrastructure/persistence/sqlite/SqliteConnection.h>

#include <cstdint>
#include <string>
#include <vector>

struct sqlite3_stmt;

namespace anof::infrastructure::sqlite {

/// 封装单次执行的预编译语句。先绑定参数，再逐次调用 step 并读取当前行。
/// 参数从 1 开始，结果列从 0 开始。语句销毁时释放底层资源，在此之前连接须保持有效。
class SqliteStatement {
public:
    /// 预编译一条非空 SQL 语句，拒绝尾随的其他指令。
    static Result<std::unique_ptr<SqliteStatement>> prepare(SqliteConnection& connection, std::string_view sql);
    ~SqliteStatement();
    SqliteStatement(const SqliteStatement&) = delete;
    SqliteStatement& operator=(const SqliteStatement&) = delete;

    /// 在首次取行前按有符号整数绑定。
    Result<void> bindInt64(int index, std::int64_t value);
    /// 按给定长度复制文本，空串不会绑定为 NULL。
    Result<void> bindText(int index, std::string_view value);
    /// 复制指定长度的二进制值，输入仅在本次调用期间借用。
    Result<void> bindBlob(int index, const void* data, std::size_t size);
    /// 显式写入空值，区别于零长度数据。
    Result<void> bindNull(int index);
    /// 执行语句并前进到下一行。返回 true 时可读取当前行，返回 false 或失败后不能再次调用。
    Result<bool> step();
    /// 只读取当前行的整数，不允许文本隐式转换。
    Result<std::int64_t> integer(int column) const;
    /// 复制当前文本列，下一次取行后仍然有效。
    Result<std::string> text(int column) const;
    /// 借用当前行中不超过字节上限的文本。视图到下次取行或语句销毁为止，仅供内部即时解码。
    Result<std::string_view> boundedTextView(int column, std::size_t limit) const;
    /// 复制当前行的二进制列，不返回数据库内部地址。
    Result<std::vector<std::uint8_t>> blob(int column) const;
    /// 判断当前列是否为空，列号越界仍报告错误。
    Result<bool> isNull(int column) const;

private:
    SqliteStatement(SqliteConnection& connection, sqlite3_stmt* statement) : connection_(connection), statement_(statement) {}
    /// 检查当前是否有可读行且列号在范围内。
    bool validColumn(int column) const;
    /// 将参数绑定结果转换为仓储结果，失败时在连接上记录绑定诊断。
    Result<void> bound(int code);
    SqliteConnection& connection_;
    sqlite3_stmt* statement_;
    bool started_ = false;
    bool row_ = false;
    bool finished_ = false;
};

}  // namespace anof::infrastructure::sqlite
