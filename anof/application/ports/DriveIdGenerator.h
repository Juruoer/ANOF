// 为移入回收站的记录分配独立于原节点的标识。

#pragma once
#include <anof/core/Id.h>
namespace anof {
/// 在节点标识之外为回收记录分配独立身份。
class DriveIdGenerator {
public:
    virtual ~DriveIdGenerator() = default;
    virtual Result<TrashId> trashId() = 0;
};
}  // namespace anof
