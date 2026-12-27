// 提交列表翻页、历史隐藏和目标路径恢复请求。

#pragma once
#include <anof/application/browse/BrowseCommands.h>
#include <anof/application/ports/TaskDispatcher.h>
namespace anof {
/// 异步提交分页浏览、搜索、历史记录管理和按原路径恢复请求。
/// 同步拒绝时不回调，接纳后延后通知一次。取消不会撤销已提交的变更。
class BrowseDispatcher {
public:
    virtual ~BrowseDispatcher() = default;

    /// 异步分页读取指定父目录的直接子项。
    virtual TaskSubmission submit(RequestContext, BrowseChildrenCommand, Completion<BrowseNodePage>) = 0;

    /// 异步在指定空间内按检索文本查找节点。
    virtual TaskSubmission submit(RequestContext, BrowseSearchCommand, Completion<BrowseNodePage>) = 0;

    /// 按空间列出回收记录，可进一步限定根节点。
    virtual TaskSubmission submit(RequestContext, BrowseTrashCommand, Completion<BrowseTrashPage>) = 0;

    /// 按用户字段排序查询账户列表。
    virtual TaskSubmission submit(RequestContext, BrowseUsersCommand, Completion<BrowseUserPage>) = 0;

    /// 异步分页读取可见邀请，续页沿用首次查询的状态判断时间。
    virtual TaskSubmission submit(RequestContext, BrowseInvitesCommand, Completion<InviteListingPage>) = 0;

    /// 按上传字段分页查询当前账户的记录。
    virtual TaskSubmission submit(RequestContext, BrowseUploadsCommand, Completion<BrowseUploadPage>) = 0;

    /// 按服务端上传标识读取历史详情。
    virtual TaskSubmission submit(RequestContext, GetUploadHistoryCommand, Completion<UploadHistoryView>) = 0;

    /// 按当前账户的客户端操作号查找原上传任务。
    virtual TaskSubmission submit(RequestContext, FindUploadHistoryCommand, Completion<UploadHistoryView>) = 0;

    /// 异步读取回收记录及删除时保存的路径。
    virtual TaskSubmission submit(RequestContext, GetHistoricalTrashCommand, Completion<HistoricalTrashView>) = 0;

    /// 异步隐藏上传历史，保留用于查重和清理的任务记录。
    virtual TaskSubmission submit(RequestContext, HideUploadHistoryCommand, Completion<UploadHistoryVisibility>) = 0;

    /// 按回收记录版本尝试恢复到原路径。
    virtual TaskSubmission submit(RequestContext, RestoreOriginalPathCommand, Completion<NodeDetails>) = 0;
};
}  // namespace anof
