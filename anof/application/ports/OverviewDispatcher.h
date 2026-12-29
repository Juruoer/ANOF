// 定义管理员首页的聚合结果及独立刷新运行时占用的入口。
#pragma once
#include <anof/application/ports/TransferPolicyDispatcher.h>
#include <anof/application/transfer/TransferCommands.h>
#include <anof/domain/instance/QuotaDefaults.h>
#include <anof/domain/sharing/SharingSettings.h>
#include <anof/domain/transfer/InstanceTransferLimits.h>

namespace anof {
/// 记录同一事件循环时刻的名额占用，匿名下载已包括在下载总量中。
struct RuntimeUsage {
    std::size_t concurrentUploads, concurrentDownloads, anonymousDownloads;
    UtcTime sampledAt;
    /// 检查数字能否来自实例并发保护的快照，即使名额全空也有效。
    bool valid() const noexcept {
        return anonymousDownloads <= concurrentDownloads && concurrentDownloads <= 16 && concurrentUploads <= 16;
    }
};
/// 聚合管理员可读的设置和占用。元数据、运行时和磁盘分别采样，不提供跨资源的写条件。
struct AdminOverview {
    UserCount registered;
    UserLimit limit;
    std::size_t activeShares;
    UtcTime metadataSampledAt;
    RuntimeUsage runtime;
    StorageView storage;
    QuotaDefaultsView quotaDefaults;
    RateDefaultsView transferRateDefaults;
    InstanceTransferLimits transferLimits;
    SharingSettings sharing;
};
/// 两个入口均须鉴权。拒绝无回调，接纳后通过所属循环交付一次。
class OverviewDispatcher {
public:
    virtual ~OverviewDispatcher() = default;
    /// 聚合首页数据，取样期间不能持有元数据事务。
    virtual TaskSubmission overview(RequestContext, Completion<AdminOverview>) = 0;
    /// 只刷新名额占用，禁止采样磁盘。
    virtual TaskSubmission runtimeUsage(RequestContext, Completion<RuntimeUsage>) = 0;
};
}  // namespace anof
