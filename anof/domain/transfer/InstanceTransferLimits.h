// 汇集启动时加载的传输限制，供管理员查询配置快照。

#pragma once

#include <anof/domain/transfer/TransferPolicySettings.h>
#include <anof/domain/transfer/UploadSettings.h>

namespace anof {
/// 启动策略的值快照。保留未裁剪的账户默认并发，不包含账户速率、实时计数或巡检参数。
class InstanceTransferLimits {
public:
    /// 核对上传期限后保存配置快照，不合并用户覆盖值。
    static Result<InstanceTransferLimits> from(const TransferPolicySettings& policy, const UploadSettings& uploads) {
        if (!uploads.time.valid()) return ErrorCode::InvalidArgument;
        return InstanceTransferLimits(policy, uploads);
    }

    TransferRates totalRates() const noexcept { return totalRates_; }
    TransferCount instanceUploads() const noexcept { return instanceUploads_; }
    TransferCount instanceDownloads() const noexcept { return instanceDownloads_; }
    TransferCount defaultUploads() const noexcept { return defaultUploads_; }
    TransferCount defaultDownloads() const noexcept { return defaultDownloads_; }
    UploadCapacityLimits capacity() const noexcept { return capacity_; }
    UploadLifetimePolicy time() const noexcept { return time_; }

private:
    InstanceTransferLimits(const TransferPolicySettings& policy, const UploadSettings& uploads)
        : totalRates_(policy.totalRates), instanceUploads_(policy.instanceMax), instanceDownloads_(policy.instanceDownloads), defaultUploads_(policy.defaultUploads), defaultDownloads_(policy.downloadsPerUser), capacity_(uploads.capacity), time_(uploads.time) {}

    TransferRates totalRates_;
    TransferCount instanceUploads_;
    TransferCount instanceDownloads_;
    TransferCount defaultUploads_;
    TransferCount defaultDownloads_;
    UploadCapacityLimits capacity_;
    UploadLifetimePolicy time_;
};
}  // namespace anof
