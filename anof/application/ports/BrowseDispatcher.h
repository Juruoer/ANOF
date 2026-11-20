#pragma once
#include <anof/application/browse/BrowseCommands.h>
#include <anof/application/ports/TaskDispatcher.h>
namespace anof {
// 与其他dispatcher相同：拒绝无回调；接纳后延后且恰一次完成，取消不等于回滚。
class BrowseDispatcher {
public:
    virtual ~BrowseDispatcher() = default;
    virtual TaskSubmission submit(RequestContext, BrowseChildrenCommand, Completion<BrowseNodePage>) = 0;
    virtual TaskSubmission submit(RequestContext, BrowseSearchCommand, Completion<BrowseNodePage>) = 0;
    virtual TaskSubmission submit(RequestContext, BrowseTrashCommand, Completion<BrowseTrashPage>) = 0;
    virtual TaskSubmission submit(RequestContext, BrowseUsersCommand, Completion<BrowseUserPage>) = 0;
    virtual TaskSubmission submit(RequestContext, BrowseInvitesCommand, Completion<InviteListingPage>) = 0;
    virtual TaskSubmission submit(RequestContext, BrowseUploadsCommand, Completion<BrowseUploadPage>) = 0;
    virtual TaskSubmission submit(RequestContext, GetUploadHistoryCommand, Completion<UploadHistoryView>) = 0;
    virtual TaskSubmission submit(RequestContext, FindUploadHistoryCommand, Completion<UploadHistoryView>) = 0;
    virtual TaskSubmission submit(RequestContext, GetHistoricalTrashCommand, Completion<HistoricalTrashView>) = 0;
    virtual TaskSubmission submit(RequestContext, HideUploadHistoryCommand, Completion<UploadHistoryVisibility>) = 0;
    virtual TaskSubmission submit(RequestContext, RestoreOriginalPathCommand, Completion<NodeDetails>) = 0;
};
}  // namespace anof
