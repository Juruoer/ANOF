// 定义注销任务列表的筛选条件与翻页位置。

#pragma once

#include <anof/core/Page.h>
#include <anof/domain/identity/AccountDeletion.h>
#include <anof/domain/identity/IdentityValues.h>

namespace anof {
/// 注销任务列表的过滤状态，处理阶段由任务详情描述。
enum class DeletionState { Processing,
                           Blocked,
                           Completed };

/// 记录注销列表上一页的末项。受理时间相同时，用用户标识区分，避免翻页时遗漏任务。
struct DeletionPosition {
    UtcTime acceptedAt;
    UserId userId;
};

/// 供管理员查看单个注销任务的进度。
struct DeletionListItem {
    AccountDeletionStatus status;
    std::optional<LoginName> loginName;
};

/// 注销任务和后续读取位置，游标绑定由应用层完成。
using DeletionListPage = Page<DeletionListItem, DeletionPosition>;
}  // namespace anof
