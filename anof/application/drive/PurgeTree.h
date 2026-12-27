// 声明手动永久删除与回收站到期清理共用的事务内子树清除操作。

#pragma once
#include <anof/application/ports/DriveMetadataStore.h>
namespace anof {
/// 永久移除回收条目及其子树，结算占用并更新内容引用。
/// 调用方负责授权/到期与条件校验；复用同一事务，不自行提交。
Result<void> purgeTree(DriveTransaction&, const TrashEntry&, UtcTime, RequestId, DriveActor);
}  // namespace anof
