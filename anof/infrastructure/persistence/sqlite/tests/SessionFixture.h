// 为直接构造会话的约束和故障测试补齐独立标识，不从凭据派生。
#pragma once

#include <cstdint>
#include <string>

namespace anof::infrastructure::sqlite::testing {
/// 接收测试源码给出的七列 SQL 表达式。多行种子按插入顺序分配标识。
inline std::string sessionInsert(std::string values, std::int64_t number = 1) {
    values += ",printf('00000000-0000-4000-8000-%012llx'," + std::to_string(number) + ")";
    values += ",zeroblob(16),NULL,NULL";
    return "INSERT INTO sessions VALUES(" + values + ")";
}
}  // namespace anof::infrastructure::sqlite::testing
