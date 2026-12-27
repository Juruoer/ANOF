// 在传输事务中维护实例内容预算及上传的物理预留。

#pragma once
#include <anof/domain/transfer/Storage.h>

namespace anof {
/// 读取实例物理账目，实际磁盘余量需另行采样。
class StorageReader {
public:
    virtual ~StorageReader() = default;

    /// 读取物理账本，不能将预算余额当作实际磁盘余量。
    virtual Result<StorageSnapshot> get() = 0;
};

/// 随上传登记、发布和清理推进实例物理账目。
class StorageRepository : public StorageReader {
public:
    /// 按预期版本修改实例的物理存储预算。
    /// 必须与 Upload/逻辑配额/审计处于同一事务；语义与领域纯计算一致。
    virtual Result<StorageSnapshot> setBudget(Revision expected, ByteCount) = 0;

    /// 为待落盘的内容预留物理字节。
    virtual Result<void> reserve(ByteCount) = 0;

    /// 归还未兑现的物理预留，不能用于扣减已保留的对象。
    virtual Result<void> releaseReservation(ByteCount) = 0;

    /// 只结转发布后保留的字节数。上传期间为备用尾槽预留的差额要在同一事务另行归还。
    virtual Result<void> publishReservation(ByteCount) = 0;
};
}  // namespace anof
