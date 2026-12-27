// 维护实例级节点总账，区分已经创建的节点和上传预留的名额。

#pragma once
#include <anof/core/Quantity.h>
namespace anof {
inline constexpr std::int64_t kInstanceNodeLimit = 100000;

/// 汇总仍占用物理空间的对象，删除中的对象已计入待回收量。
struct GcStatistics {
    ByteCount pendingBytes;
    NodeCount pendingObjects;
    ByteCount deletingBytes;
    NodeCount deletingObjects;
    ByteCount quarantinedBytes;
    NodeCount quarantinedObjects;
    ByteCount unavailableBytes;
    NodeCount unavailableObjects;
};

/// pending/quarantine/unavailable互不重叠；deleting为pending子集。
Result<void> validateStorageStatistics(const GcStatistics&, ByteCount retained);

/// 实例节点总账，已用与预留之和受同一个上限约束。
struct NodeAccounting {
    NodeCount used;
    NodeCount reserved;
    Revision revision;
};

/// 检查已用与预留合计是否仍在实例上限内。
Result<void> validateNodeAccounting(const NodeAccounting&);

/// 为直接创建的节点增加用量，返回变更后的账本。
Result<NodeAccounting> chargeNodes(NodeAccounting, NodeCount);

/// 为尚未发布的上传保留节点名额。
Result<NodeAccounting> reserveNodes(NodeAccounting, NodeCount);

/// 把已有预留转为已用，避免发布时重复占用名额。
Result<NodeAccounting> publishNodes(NodeAccounting, NodeCount);

/// 永久移除节点后扣回用量，移入回收站时仍需保留。
Result<NodeAccounting> releaseUsedNodes(NodeAccounting, NodeCount);

/// 归还未发布节点的预留，不能抵扣已用名额。
Result<NodeAccounting> releaseReservedNodes(NodeAccounting, NodeCount);
}  // namespace anof
