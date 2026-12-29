// 提供实例默认速率和成员传输策略的查询与条件修改。

#pragma once
#include <anof/application/ports/TransferMetadataStore.h>
#include <anof/application/ports/TransferPolicyDispatcher.h>

namespace anof {
/// 复用管理员概况的当前快照，保留配置默认值、在线覆盖和版本标记。
Result<RateDefaultsView> readRateDefaults(TransferPolicyReader&, InstanceId, const TransferPolicySettings&);
/// 读取并合并账户策略，供当前传输决定可用并发数和速率。
Result<TransferAdmissionPolicy> readAdmission(TransferPolicyReader&, UserId, const TransferPolicySettings&);

/// 为传输调度提供上传和下载各自的并发名额与速率上限。
/// 解析实例默认与用户覆盖的传输策略，更新时核对调用者持有的版本。
class PolicyService {
public:
    PolicyService(TransferMetadataStore& store, Clock& clock, TransferPolicySettings settings, UploadSettings uploads = {})
        : store_(store), clock_(clock), settings_(settings), uploads_(uploads) {}

    /// 读取本人的上传记录占用与登记限制。
    Result<UploadCapacityView> execute(const RequestContext&, GetMyUploadCapacity);

    /// 查询本人或管理员指定用户的下载并发上限。
    Result<DownloadConcurrencyView> execute(const RequestContext&, GetDownloadConcurrency);

    /// 按版本调整用户下载并发数，清空时恢复继承。
    Result<DownloadConcurrencyView> execute(const RequestContext&, SetDownloadConcurrency);

    /// 查询本人或管理员指定用户的有效上传并发数。
    Result<UploadConcurrencyView> execute(const RequestContext&, GetUploadConcurrency);

    /// 按版本调整用户上传并发数，清空时恢复继承。
    Result<UploadConcurrencyView> execute(const RequestContext&, SetUploadConcurrency);

    /// 读取实例当前生效的默认速率。
    Result<RateDefaultsView> execute(const RequestContext&, GetRateDefaults);

    /// 按方向替换在线默认速率，缺省方向回到配置值。
    Result<RateDefaultsView> execute(const RequestContext&, SetRateDefaults);

    /// 查询本人或管理员指定用户的有效速率。
    Result<UserRatesView> execute(const RequestContext&, GetUserRates);

    /// 按方向替换用户速率，零表示不限速，缺省表示继承。
    Result<UserRatesView> execute(const RequestContext&, SetUserRates);

private:
    /// 在读快照中完成授权后调用查询，admin 指定是否要求管理员身份。
    template <class View, class F>
    Result<View> read(const RequestContext&, bool admin, F);

    /// 在同一事务内协调管理员授权、变更和提交。
    template <class View, class F>
    Result<View> write(const RequestContext&, F);
    TransferMetadataStore& store_;
    Clock& clock_;
    TransferPolicySettings settings_;
    UploadSettings uploads_;
};
}  // namespace anof
