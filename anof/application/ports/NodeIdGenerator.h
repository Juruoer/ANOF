// 在创建或复制节点前分配新的节点标识。

#pragma once

#include <anof/core/Id.h>

namespace anof {

/// 为新文件或目录分配节点标识，生成标识并不代表节点已提交。
class NodeIdGenerator {
public:
    virtual ~NodeIdGenerator() = default;
    virtual Result<NodeId> next() = 0;
};

}  // namespace anof
