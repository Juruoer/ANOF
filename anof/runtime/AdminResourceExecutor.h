#pragma once

#include <anof/application/ports/AdminResourceDispatcher.h>
#include <anof/runtime/MetadataExecutor.h>

namespace anof::runtime {
// 仅所属循环投递和停止。任务、取消句柄和完成槽均由 metadata 管理，已接纳任务不借用本对象。
class AdminResourceExecutor final : public AdminResourceDispatcher {
public:
    AdminResourceExecutor(muduox::net::EventLoop&, MetadataExecutor&, InstanceTransferLimits);
    void requestStop();
    TaskSubmission submit(RequestContext, GetQuotaDefaults, Completion<QuotaDefaultsView>) override;
    TaskSubmission submit(RequestContext, SetQuotaDefaults, Completion<QuotaDefaultsView>) override;
    TaskSubmission submit(RequestContext, GetInstanceTransferLimits, Completion<InstanceTransferLimits>) override;

private:
    template <class Command, class T>
    TaskSubmission enqueue(RequestContext, Command, Completion<T>);

    muduox::net::EventLoop& loop_;
    MetadataExecutor& metadata_;
    const InstanceTransferLimits limits_;
    bool stopping_ = false;
};
}  // namespace anof::runtime
