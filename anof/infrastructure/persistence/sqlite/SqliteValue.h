// 把数据库原始列转换为规范标识、受限数量和领域值。

#pragma once

#include <anof/core/Clock.h>
#include <anof/core/Id.h>
#include <anof/domain/drive/Space.h>
#include <anof/domain/identity/Principal.h>
#include <anof/domain/identity/SessionDigest.h>
#include <anof/infrastructure/persistence/sqlite/SqliteStatement.h>

namespace anof::infrastructure::sqlite {

/// 从文本列还原类型化标识。目标类型须能解析和规范回写，拒绝非规范表示。
template <typename IdType>
Result<IdType> readId(const SqliteStatement& statement, int column) {
    auto text = statement.text(column);
    if (!text) return text.error();
    auto value = IdType::parse(text.value());
    if (!value || value.value().toString() != text.value()) return ErrorCode::IntegrityError;
    return std::move(value).value();
}

/// 读取有符号整数并交给目标数量类型校验范围。
template <typename QuantityType>
Result<QuantityType> readQuantity(const SqliteStatement& statement, int column) {
    auto integer = statement.integer(column);
    if (!integer) return integer.error();
    auto value = QuantityType::from(integer.value());
    if (!value) return ErrorCode::IntegrityError;
    return value.value();
}

/// 按 Unix 纪元微秒还原时间点。
Result<UtcTime> readTime(const SqliteStatement& statement, int column);
/// 从二进制列读取会话摘要，长度须与摘要宽度一致。
Result<SessionDigest> readSessionDigest(const SqliteStatement& statement, int column);
/// 读取固定宽度的二进制摘要，拒绝文本替代。
Result<std::array<std::uint8_t, 32>> readDigest(const SqliteStatement& statement, int column);
/// 将整数列解码为布尔值，只接受零或一。
Result<bool> readBoolean(const SqliteStatement& statement, int column);
/// 从持久化编码还原账户角色，拒绝未知值。
Result<UserRole> readUserRole(const SqliteStatement& statement, int column);
/// 按固定编码读取空间类型，未知值报告完整性错误。
Result<SpaceKind> readSpaceKind(const SqliteStatement& statement, int column);

}  // namespace anof::infrastructure::sqlite
