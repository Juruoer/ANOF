// 提供回收站根记录和过期扫描的事务入口。

#pragma once
#include <anof/application/ports/TrashRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransactionContext.h>
namespace anof::infrastructure::sqlite {
/// 借用目录事务保存每棵已删除子树的根信息，成员和路径须同步变更。
class SqliteTrashRepository final : public TrashRepository {
public:
    explicit SqliteTrashRepository(SqliteTransactionContext& c) : context_(c) {}
    /// 按回收站身份读取删除时的根及计量汇总。
    Result<std::optional<TrashEntry>> find(TrashId) override;
    /// 按截止时间分批选出到期条目。
    Result<Page<TrashEntry, TrashExpiryPosition>> expired(UtcTime, PageSize, std::optional<TrashExpiryPosition>) override;
    /// 登记子树汇总，历史路径由同一事务另行保存。
    Result<void> insert(const TrashEntry&) override;
    /// 移除回收站条目，由外层事务完成成员恢复或清除。
    Result<void> erase(TrashCondition) override;

private:
    SqliteTransactionContext& context_;
};
}  // namespace anof::infrastructure::sqlite
