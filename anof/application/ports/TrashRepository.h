// 保存回收站记录，并为恢复、永久删除和到期扫描提供查询。

#pragma once
#include <anof/domain/drive/Trash.h>
#include <anof/domain/identity/Principal.h>
namespace anof {
/// 定位回收项并按期限筛选后台清理候选。
class TrashReader {
public:
    virtual ~TrashReader() = default;

    /// 内部权威读取不代表授权；应用负责find后的空间及整项权限检查。
    virtual Result<std::optional<TrashEntry>> find(TrashId) = 0;

    /// 分页筛选已到期记录，执行清除前仍须复核版本。
    virtual Result<Page<TrashEntry, TrashExpiryPosition>> expired(UtcTime, PageSize, std::optional<TrashExpiryPosition>) = 0;
};

/// 与子树摘除、恢复或永久清除同步维护回收记录。
class TrashRepository : public TrashReader {
public:
    /// 保存一棵已摘除子树的回收信息。
    virtual Result<void> insert(const TrashEntry&) = 0;

    /// 移除回收记录，子树恢复或永久清除由同一事务协调。
    virtual Result<void> erase(TrashCondition) = 0;
};
}  // namespace anof
