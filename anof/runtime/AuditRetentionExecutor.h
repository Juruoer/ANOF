// 约定定期审计裁剪的启动、暂停及排空条件。

#pragma once
#include <anof/application/ports/AuditRetention.h>
#include <anof/runtime/MetadataExecutor.h>
namespace anof::runtime {
/// 在共享元数据线程分批清理过期审计与已完成的维护记录。
class AuditRetentionExecutor {
public:
    /// 保留期限按日计算，批量上限限制每次清理工作，元数据线程由调用方管理。
    AuditRetentionExecutor(muduox::net::EventLoop&, MetadataExecutor&, AuditRetentionDays, AuditBatchSize);
    ~AuditRetentionExecutor();

    /// 启动周期检查，停止后不能重新启用。
    void start();

    /// 上一批未结束或已暂停时跳过本次调度。
    void tick();

    /// 禁止发起下一批，并在当前任务返回后通知调用方。
    void requestStop(std::function<void()> = {});

    /// 确认已请求停止且没有待交付的裁剪结果。
    bool stopped() const;

    /// 报告是否因不能安全自动重试的错误暂停。
    bool paused() const;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};
}  // namespace anof::runtime
