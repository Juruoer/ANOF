// 提供有界的列表、检索、历史管理和原路径恢复入口。

#pragma once
#include <anof/application/ports/BrowseDispatcher.h>
#include <anof/application/ports/HistoryDeletionDispatcher.h>
#include <anof/runtime/MetadataExecutor.h>
namespace anof::runtime {
/// 将浏览、搜索、历史管理和按原路径恢复请求交给元数据线程，结果送回所属事件循环。
/// 提交和停止都在该循环执行。直接复用元数据队列，析构前须等已接纳任务完成并释放名额。
class BrowseExecutor final : public BrowseDispatcher {
public:
    /// 随浏览任务一起受理和排空，删除提交未知时不重试。
    TaskSubmission submit(RequestContext, DeleteUploadHistoryCommand, Completion<void>);

    /// 在共享元数据队列之外限制浏览请求数，完成回调退出前仍占用名额。
    BrowseExecutor(muduox::net::EventLoop&, MetadataExecutor&, std::size_t maxInFlight = 128);
    ~BrowseExecutor() override;
    BrowseExecutor(const BrowseExecutor&) = delete;
    BrowseExecutor& operator=(const BrowseExecutor&) = delete;

    /// 停止接纳新命令，已接纳任务继续交付。
    void requestStop();

    /// 确认停止已开始且任务全部退出。
    bool stopped() const;

    /// 统计已接纳但尚未完成回调的请求。
    std::size_t outstanding() const;

    /// 异步分页读取指定父目录的直接子项。
    TaskSubmission submit(RequestContext, BrowseChildrenCommand, Completion<BrowseNodePage>) override;

    /// 异步在指定空间内按检索文本查找节点。
    TaskSubmission submit(RequestContext, BrowseSearchCommand, Completion<BrowseNodePage>) override;

    /// 按空间列出回收记录，可进一步限定根节点。
    TaskSubmission submit(RequestContext, BrowseTrashCommand, Completion<BrowseTrashPage>) override;

    /// 按用户字段排序查询账户列表。
    TaskSubmission submit(RequestContext, BrowseUsersCommand, Completion<BrowseUserPage>) override;

    /// 异步分页读取可见邀请，续页沿用首次查询的状态判断时间。
    TaskSubmission submit(RequestContext, BrowseInvitesCommand, Completion<InviteListingPage>) override;

    /// 按上传字段分页查询当前账户的记录。
    TaskSubmission submit(RequestContext, BrowseUploadsCommand, Completion<BrowseUploadPage>) override;

    /// 按服务端上传标识读取历史详情。
    TaskSubmission submit(RequestContext, GetUploadHistoryCommand, Completion<UploadHistoryView>) override;

    /// 按当前账户的客户端操作号查找原上传任务。
    TaskSubmission submit(RequestContext, FindUploadHistoryCommand, Completion<UploadHistoryView>) override;

    /// 异步读取回收记录及删除时保存的路径。
    TaskSubmission submit(RequestContext, GetHistoricalTrashCommand, Completion<HistoricalTrashView>) override;

    /// 按回收记录版本尝试恢复到原路径。
    TaskSubmission submit(RequestContext, RestoreOriginalPathCommand, Completion<NodeDetails>) override;

private:
    /// 将命令移交元数据线程，在所属循环消费结果。
    template <class C, class T>
    TaskSubmission enqueue(RequestContext, C, Completion<T>);
    muduox::net::EventLoop& loop_;
    MetadataExecutor& metadata_;
    const std::size_t limit_;
    std::size_t outstanding_ = 0;
    bool stopping_ = false;
};
}  // namespace anof::runtime
