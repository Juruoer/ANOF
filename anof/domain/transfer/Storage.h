// 区分已保留内容、在途上传预留和可调整的实例预算。

#pragma once
#include <anof/core/Quantity.h>

namespace anof {
/// 按实例汇总保留与预留字节，版本用于并发修改检查。
struct StorageSnapshot {
    ByteCount budget;
    ByteCount retained;
    ByteCount reserved;
    Revision revision;
};

/// 输入可暂时超预算（允许读取/清理），但总量必须可表示；新预留不允许超过预算。
Result<StorageSnapshot> releaseRetainedStorage(StorageSnapshot, ByteCount);

/// 核对预期版本后返回调整预算的新账本。
Result<StorageSnapshot> setStorageBudget(StorageSnapshot, Revision expected, ByteCount);

/// 为新上传增加物理预留，超预算时拒绝。
Result<StorageSnapshot> reserveStorage(StorageSnapshot, ByteCount);

/// 归还尚未转为保留量的物理预留。
Result<StorageSnapshot> releaseStorage(StorageSnapshot, ByteCount);

/// 把发布所需的预留转为实际保留量。
Result<StorageSnapshot> publishStorage(StorageSnapshot, ByteCount);
}  // namespace anof
