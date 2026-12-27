// 提供空间身份和私有归属的查询及初始化写入。

#pragma once

#include <anof/application/ports/SpaceRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransactionContext.h>

namespace anof::infrastructure::sqlite {

/// 在当前事务内解析空间归属，调用方负责在相同视图中完成会话授权。
class SqliteSpaceRepository final : public SpaceRepository {
public:
    explicit SqliteSpaceRepository(SqliteTransactionContext& context) : context_(context) {}
    /// 按空间身份读取归属与根节点信息。
    Result<std::optional<Space>> find(SpaceId id) override;
    /// 按用户身份定位私有空间，不能用登录名代替。
    Result<std::optional<Space>> findPrivate(UserId) override;
    /// 按当前主体列出可访问的空间。
    Result<std::vector<Space>> listAccessible(UserId) override;
    /// 在引导或注册事务中登记空间，根节点由同一事务建立。
    Result<void> insert(const Space&) override;

private:
    SqliteTransactionContext& context_;
};

}  // namespace anof::infrastructure::sqlite
