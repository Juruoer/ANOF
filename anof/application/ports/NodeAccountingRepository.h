// 维护实例节点账本的已用量、预留量与结转操作。

#pragma once
#include <anof/domain/drive/NodeAccounting.h>
namespace anof {
/// 读取实例级节点账，不按空间或用户拆分。
class NodeAccountingReader {
public:
    virtual ~NodeAccountingReader() = default;

    /// 取得包含已用、预留和版本的当前账本。
    virtual Result<NodeAccounting> get() = 0;
};

/// 与目录树或上传操作一起更新实例节点总量。
class NodeAccountingRepository : public NodeAccountingReader {
public:
    /// 与用户/Node/Upload/额度/审计共用事务，语义等同领域纯计算，禁止绝对值覆盖。
    virtual Result<void> chargeUsed(NodeCount) = 0;

    /// 永久移除节点后释放已用名额。
    virtual Result<void> releaseUsed(NodeCount) = 0;

    /// 为待发布节点预先占用名额。
    virtual Result<void> reserve(NodeCount) = 0;

    /// 发布时把预留转为已用。
    virtual Result<void> commitReservation(NodeCount) = 0;

    /// 归还不再发布的节点名额。
    virtual Result<void> releaseReservation(NodeCount) = 0;
};
}  // namespace anof
