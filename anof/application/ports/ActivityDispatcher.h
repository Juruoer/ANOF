// 为账户历史和管理员按需统计提供有界异步提交入口。
#pragma once
#include <anof/application/RequestContext.h>
#include <anof/application/ports/TaskDispatcher.h>
#include <anof/domain/drive/StorageComposition.h>
#include <anof/domain/identity/Activity.h>

namespace anof {
/// 请求参数与已验签的续页数据分别传入，授权后再核对二者。
struct ActivityFilter {
    std::optional<ActivityCategory> category;
    std::optional<ActivityType> type;
    std::optional<UtcTime> from, to;
    PageSize limit = PageSize::from(50).value();
    std::optional<ActivityCursor> cursor;
};
/// 空目标仅用于本人入口。显式指定自己也必须通过管理员授权。
struct SecurityEventsCommand {
    ActivityFilter filter;
    std::optional<UserId> target;
};
/// 按关联账户过滤管理员操作，不能用于读取个人事件。
struct AuditEventsCommand {
    ActivityFilter filter;
    std::optional<UserId> related;
};
/// 独立请求详细统计，不并入实例概览。
struct StorageStatisticsCommand {};
/// 对外续页已绑定本次查询和授权身份，编码和签名由接入层完成。
using SecurityEventPage = Page<SecurityEvent, ActivityCursor>;
using AdminAuditPage = Page<AdminAuditEvent, ActivityCursor>;

/// 同步拒绝不回调。接纳后在所属循环回调一次，启动前取消也交付完成通知。
class ActivityDispatcher {
public:
    virtual ~ActivityDispatcher() = default;
    /// 读取本人或管理员指定成员的安全记录。
    virtual TaskSubmission submit(RequestContext, SecurityEventsCommand, Completion<SecurityEventPage>) = 0;
    /// 读取管理员操作历史。
    virtual TaskSubmission submit(RequestContext, AuditEventsCommand, Completion<AdminAuditPage>) = 0;
    /// 查询实例存储明细。
    virtual TaskSubmission submit(RequestContext, StorageStatisticsCommand, Completion<StorageComposition>) = 0;
};
}  // namespace anof
