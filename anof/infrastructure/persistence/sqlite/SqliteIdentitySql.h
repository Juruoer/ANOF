// 提供事务内的参数化查询与条件写入辅助接口。

#pragma once

#include <anof/infrastructure/persistence/sqlite/SqliteStatement.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransactionContext.h>

#include <initializer_list>
#include <variant>

namespace anof::infrastructure::sqlite::detail {
/// 表示按字节数绑定的二进制参数，允许内含零字节。数据须保持有效至绑定完成。
struct BlobParameter {
    const void* data;
    std::size_t size;
};
/// 表示一项待绑定的 SQL 参数。文本和二进制数据借用到绑定完成，SQLite 使用 TRANSIENT 复制输入。
struct Parameter {
    std::variant<std::nullptr_t, std::int64_t, std::string_view, BlobParameter> value;
    Parameter(std::nullptr_t) : value(nullptr) {}
    Parameter(std::int64_t n) : value(n) {}
    Parameter(std::string_view s) : value(s) {}
    Parameter(const std::string& s) : value(std::string_view(s)) {}
    Parameter(const char* s) : value(std::string_view(s)) {}
    Parameter(BlobParameter b) : value(b) {}
};
/// 按顺序绑定后返回尚未取行的语句，连接必须存活到语句销毁。
Result<std::unique_ptr<SqliteStatement>> query(SqliteTransactionContext&, std::string_view, std::initializer_list<Parameter> = {});
/// 执行不应返回行的写语句，返回直接变更行数。
Result<std::int64_t> write(SqliteTransactionContext&, std::string_view, std::initializer_list<Parameter> = {});
/// 要求恰好命中一行，其他行数会使当前事务失效。
Result<void> one(SqliteTransactionContext&, const Result<std::int64_t>&);
}  // namespace anof::infrastructure::sqlite::detail
