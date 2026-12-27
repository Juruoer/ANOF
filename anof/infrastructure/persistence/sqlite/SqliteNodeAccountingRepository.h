// 提供全实例节点额度的扣减、预留、转用和归还。

#pragma once
#include <anof/application/ports/NodeAccountingRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransactionContext.h>
namespace anof::infrastructure::sqlite {
/// 节点账本与个人额度分开计量，所有操作借用当前事务。
class SqliteNodeAccountingRepository final : public NodeAccountingRepository {
public:
    explicit SqliteNodeAccountingRepository(SqliteTransactionContext& c) : context_(c) {}
    /// 读取并验证全局已用和预留节点数。
    Result<NodeAccounting> get() override;
    /// 直接计入已创建节点，不经过上传预留。
    Result<void> chargeUsed(NodeCount) override;
    /// 永久移除成员后归还已用数。
    Result<void> releaseUsed(NodeCount) override;
    /// 为仍未发布的上传预留节点名额。
    Result<void> reserve(NodeCount) override;
    /// 将已有预留转为已用，不重复占用名额。
    Result<void> commitReservation(NodeCount) override;
    /// 清理未发布上传后归还相应预留。
    Result<void> releaseReservation(NodeCount) override;

private:
    SqliteTransactionContext& context_;
};
}  // namespace anof::infrastructure::sqlite
