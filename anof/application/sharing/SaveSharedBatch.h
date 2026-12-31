// 保存分享中的文件和目录。批次只保留身份、预算和已复制的标识，不持有跨调度的事务。
#pragma once

#include <anof/application/batch/BatchProgress.h>
#include <anof/application/ports/DriveMetadataStore.h>
#include <anof/application/ports/NodeIdGenerator.h>
#include <anof/application/sharing/ShareSaveBudget.h>
#include <anof/application/sharing/VisitorService.h>

#include <set>

namespace anof {
/// 一个请求独占一份状态。预检快照不授予写权限，之后每次调用只提交一个目标。
class SaveSharedBatch {
public:
    SaveSharedBatch(RequestContext context, SaveSharedNodes command);
    /// 检查整批可见性、交叠和总量。失败时尚未写入任何副本。
    Result<void> prepare(DriveMetadataStore&, VisitorService&, Clock&);
    /// 仅在预检成功后调用。返回值用于通知调度器换连接，未知提交绝不重放。
    bool step(DriveMetadataStore&, VisitorService&, Clock&, NodeIdGenerator&);
    /// 可从所属循环通知停止，正在提交的项目保留实际结果。
    void requestStop() const noexcept { command_.stop.requestStop(); }
    /// 仅在任务交回所属循环后调用。已开始的写入出现异常时保守标记结果未知。
    void failedDispatch(bool started);
    bool complete() const { return progress_.size() == command_.targets.items().size(); }
    SaveSharedNodesReply take() { return progress_.take(); }

private:
    /// 只有单个来源离开分享范围时，NotFound 才允许继续。
    Result<NodeId> save(DriveMetadataStore&, VisitorService&, Clock&, NodeIdGenerator&, bool& missingItem);
    RequestContext context_;
    SaveSharedNodes command_;
    BatchProgress<NodeId, NodeId> progress_;
    std::optional<Principal> actor_;
    ShareSaveBudget budget_;
    std::set<NodeId> selected_;
    std::set<NodeId> copied_;
};
}  // namespace anof
