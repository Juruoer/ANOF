// 为管理员资源请求提供可替换的调度回调。

#pragma once

#include <anof/application/ports/AdminResourceDispatcher.h>

namespace anof::testing {
/// 测试控制接纳、完成时机与结果，可以将完成回调保留到请求结束后。
struct AdminResourceDispatcherFixture final : AdminResourceDispatcher {
    /// 测试注入的受理函数，决定拒绝请求或接管完成通知。
    template <class Command, class Value>
    using Handler = std::function<TaskSubmission(RequestContext, Command, Completion<Value>)>;

    Handler<GetQuotaDefaults, QuotaDefaultsView> getQuotaDefaults;
    Handler<SetQuotaDefaults, QuotaDefaultsView> setQuotaDefaults;
    Handler<GetInstanceTransferLimits, InstanceTransferLimits> getInstanceTransferLimits;

    TaskSubmission submit(RequestContext ctx, GetQuotaDefaults cmd, Completion<QuotaDefaultsView> done) override {
        return getQuotaDefaults(std::move(ctx), cmd, std::move(done));
    }
    TaskSubmission submit(RequestContext ctx, SetQuotaDefaults cmd, Completion<QuotaDefaultsView> done) override {
        return setQuotaDefaults(std::move(ctx), std::move(cmd), std::move(done));
    }
    TaskSubmission submit(RequestContext ctx, GetInstanceTransferLimits cmd, Completion<InstanceTransferLimits> done) override {
        return getInstanceTransferLimits(std::move(ctx), cmd, std::move(done));
    }
};
}  // namespace anof::testing
