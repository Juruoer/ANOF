#pragma once
#include <anof/application/ports/BrowseDispatcher.h>
#include <anof/runtime/MetadataExecutor.h>
namespace anof::runtime {
// 单owner loop；复用metadata队列，不增加等待队列。析构前必须等metadata完成退休。
class BrowseExecutor final : public BrowseDispatcher {
public:
    BrowseExecutor(muduox::net::EventLoop&, MetadataExecutor&, std::size_t maxInFlight = 128);
    ~BrowseExecutor() override;
    BrowseExecutor(const BrowseExecutor&) = delete;
    BrowseExecutor& operator=(const BrowseExecutor&) = delete;
    void requestStop();
    bool stopped() const;
    std::size_t outstanding() const;
    TaskSubmission submit(RequestContext, BrowseChildrenCommand, Completion<BrowseNodePage>) override;
    TaskSubmission submit(RequestContext, BrowseSearchCommand, Completion<BrowseNodePage>) override;
    TaskSubmission submit(RequestContext, BrowseTrashCommand, Completion<BrowseTrashPage>) override;
    TaskSubmission submit(RequestContext, BrowseUsersCommand, Completion<BrowseUserPage>) override;
    TaskSubmission submit(RequestContext, BrowseInvitesCommand, Completion<InviteListingPage>) override;
    TaskSubmission submit(RequestContext, BrowseUploadsCommand, Completion<BrowseUploadPage>) override;
    TaskSubmission submit(RequestContext, GetUploadHistoryCommand, Completion<UploadHistoryView>) override;
    TaskSubmission submit(RequestContext, FindUploadHistoryCommand, Completion<UploadHistoryView>) override;
    TaskSubmission submit(RequestContext, GetHistoricalTrashCommand, Completion<HistoricalTrashView>) override;
    TaskSubmission submit(RequestContext, HideUploadHistoryCommand, Completion<UploadHistoryVisibility>) override;
    TaskSubmission submit(RequestContext, RestoreOriginalPathCommand, Completion<NodeDetails>) override;

private:
    template <class C, class T>
    TaskSubmission enqueue(RequestContext, C, Completion<T>);
    muduox::net::EventLoop& loop_;
    MetadataExecutor& metadata_;
    const std::size_t limit_;
    std::size_t outstanding_ = 0;
    bool stopping_ = false;
};
}  // namespace anof::runtime
