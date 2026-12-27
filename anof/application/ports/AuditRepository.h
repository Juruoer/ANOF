// 在目录创建事务中追加操作审计。

#pragma once

#include <anof/core/Result.h>
#include <anof/domain/drive/Node.h>

namespace anof {

/// 为创建目录的事务追加审计记录。
class AuditRepository {
public:
    virtual ~AuditRepository() = default;

    /// 将事件写入当前事务，业务修改与审计必须一起提交。
    virtual Result<void> append(const DirectoryCreatedEvent& event) = 0;
};

}  // namespace anof
