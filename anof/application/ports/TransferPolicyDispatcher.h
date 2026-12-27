// 异步提交实例与成员的传输策略查询和修改。

#pragma once

#include <anof/application/RequestContext.h>
#include <anof/application/ports/TaskDispatcher.h>
#include <anof/application/ports/TransferPolicyRepository.h>
#include <anof/domain/transfer/UploadSettings.h>

namespace anof {
/// 将上传设置版本和实例上限一起纳入更新条件。
struct UploadConcurrencyTag {
    InstanceId instance;
    UserId user;
    Revision revision;
    TransferCount configured;
    TransferCount instanceMax;
};

/// 将下载设置版本和实例上限一起纳入更新条件。
struct DownloadConcurrencyTag {
    InstanceId instance;
    UserId user;
    Revision revision;
    TransferCount configured;
    TransferCount instanceMax;
};

/// 记录默认速率的配置起点与在线版本。
struct RateDefaultsTag {
    InstanceId instance;
    Revision revision;
    TransferRates configured;
};

/// 将用户速率版本与继承的默认值版本一起校验。
struct UserRatesTag {
    RateDefaultsTag defaults;
    UserId user;
    Revision revision;
};

/// 区分四类设置的写入条件，不得跨资源复用。
using TransferPolicyCondition = std::variant<UploadConcurrencyTag, RateDefaultsTag, UserRatesTag, DownloadConcurrencyTag>;

/// 并列返回上传覆盖值和受实例限制后的有效值。
struct UploadConcurrencyView {
    UploadConcurrencyTag tag;
    std::optional<TransferCount> overrideValue;
    TransferCount effective;
};

/// 并列返回下载覆盖值和受实例限制后的有效值。
struct DownloadConcurrencyView {
    DownloadConcurrencyTag tag;
    std::optional<TransferCount> overrideValue;
    TransferCount effective;
};

/// 给出本人活动任务数、保留数和适用期限，不能据此预占名额。
struct UploadCapacityView {
    std::uint64_t activeCount;
    std::uint64_t recordCount;
    UploadCapacityLimits limits;
    UploadLifetimePolicy time;
};

/// 区分配置文件速率、在线覆盖和最终默认值。
struct RateDefaultsView {
    RateDefaultsTag tag;
    TransferRateOverrides overrides;
    TransferRates effective;
};

/// 说明用户上下行速率来自显式设置还是继承。
struct UserRatesView {
    UserRatesTag tag;
    TransferRates defaults;
    TransferRateOverrides overrides;
    TransferRates effective;
};

/// 省略目标时操作本人，显式指定用户时一律要求管理员权限。
struct GetUploadConcurrency {
    std::optional<UserId> target;
};

/// 查询本人或管理员指定用户的有效速率。
struct GetUserRates {
    std::optional<UserId> target;
};

/// 读取实例当前生效的默认速率。
struct GetRateDefaults {};

/// 读取本人的上传记录占用与登记限制。
struct GetMyUploadCapacity {};

/// 查询本人或管理员指定用户的下载并发上限。
struct GetDownloadConcurrency {
    std::optional<UserId> target;
};

/// 按版本调整用户下载并发数，清空时恢复继承。
struct SetDownloadConcurrency {
    UserId target;
    TransferPolicyCondition expected;
    std::optional<TransferCount> value;
};

/// 按版本调整用户上传并发数，清空时恢复继承。
struct SetUploadConcurrency {
    UserId target;
    TransferPolicyCondition expected;
    std::optional<TransferCount> value;
};

/// 按方向替换在线默认速率，缺省方向回到配置值。
struct SetRateDefaults {
    TransferPolicyCondition expected;
    TransferRateOverrides value;
};

/// 按方向替换用户速率，零表示不限速，缺省表示继承。
struct SetUserRates {
    UserId target;
    TransferPolicyCondition expected;
    TransferRateOverrides value;
};

/// 异步查询登记容量并管理下载并发名额。
class TransferCapacityDispatcher {
public:
    virtual ~TransferCapacityDispatcher() = default;

    /// 异步读取本人的上传记录占用与登记限制。
    virtual TaskSubmission submit(RequestContext, GetMyUploadCapacity, Completion<UploadCapacityView>) = 0;

    /// 异步查询本人或管理员指定用户的下载并发上限。
    virtual TaskSubmission submit(RequestContext, GetDownloadConcurrency, Completion<DownloadConcurrencyView>) = 0;

    /// 按版本调整用户下载并发数，清空时恢复继承。
    virtual TaskSubmission submit(RequestContext, SetDownloadConcurrency, Completion<DownloadConcurrencyView>) = 0;
};

/// 异步查询或修改上传并发数和双向限速。
class TransferPolicyDispatcher {
public:
    virtual ~TransferPolicyDispatcher() = default;

    /// 异步查询本人或管理员指定用户的有效上传并发数。
    virtual TaskSubmission submit(RequestContext, GetUploadConcurrency, Completion<UploadConcurrencyView>) = 0;

    /// 按版本调整用户上传并发数，清空时恢复继承。
    virtual TaskSubmission submit(RequestContext, SetUploadConcurrency, Completion<UploadConcurrencyView>) = 0;

    /// 异步读取实例当前生效的默认速率。
    virtual TaskSubmission submit(RequestContext, GetRateDefaults, Completion<RateDefaultsView>) = 0;

    /// 按方向替换在线默认速率，缺省方向回到配置值。
    virtual TaskSubmission submit(RequestContext, SetRateDefaults, Completion<RateDefaultsView>) = 0;

    /// 异步查询本人或管理员指定用户的有效速率。
    virtual TaskSubmission submit(RequestContext, GetUserRates, Completion<UserRatesView>) = 0;

    /// 按方向替换用户速率，零表示不限速，缺省表示继承。
    virtual TaskSubmission submit(RequestContext, SetUserRates, Completion<UserRatesView>) = 0;
};
}  // namespace anof
