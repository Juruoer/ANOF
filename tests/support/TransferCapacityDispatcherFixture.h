// 为传输容量和下载并发请求注入可控回调。

#pragma once

#include <anof/application/ports/TransferPolicyDispatcher.h>

namespace anof::testing {
/// 与 BatchDispatcherFixture 一样，由测试控制接纳、回调时机和结果。
struct TransferCapacityDispatcherFixture final : TransferCapacityDispatcher {
    /// 捕获容量或并发请求及完成通知，便于核对目标身份。
    template <class Command, class Value>
    using Handler = std::function<TaskSubmission(RequestContext, Command, Completion<Value>)>;

    Handler<GetMyUploadCapacity, UploadCapacityView> getMyUploadCapacity;
    Handler<GetDownloadConcurrency, DownloadConcurrencyView> getDownloadConcurrency;
    Handler<SetDownloadConcurrency, DownloadConcurrencyView> setDownloadConcurrency;

    TaskSubmission submit(RequestContext ctx, GetMyUploadCapacity cmd, Completion<UploadCapacityView> done) override {
        return getMyUploadCapacity(std::move(ctx), cmd, std::move(done));
    }
    TaskSubmission submit(RequestContext ctx, GetDownloadConcurrency cmd, Completion<DownloadConcurrencyView> done) override {
        return getDownloadConcurrency(std::move(ctx), std::move(cmd), std::move(done));
    }
    TaskSubmission submit(RequestContext ctx, SetDownloadConcurrency cmd, Completion<DownloadConcurrencyView> done) override {
        return setDownloadConcurrency(std::move(ctx), std::move(cmd), std::move(done));
    }
};
}  // namespace anof::testing
