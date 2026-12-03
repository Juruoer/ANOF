#pragma once
#include <anof/application/browse/BrowseCommands.h>
#include <anof/application/ports/NodeIdGenerator.h>
namespace anof {
// metadata worker上的短事务；不会持事务等待网络、文件或其他worker。
class BrowseService {
public:
    BrowseService(BrowseMetadataStore& store, Clock& clock, NodeIdGenerator& nodes)
        : store_(store), clock_(clock), nodes_(nodes) {}
    Result<BrowseNodePage> execute(const RequestContext&, const BrowseChildrenCommand&);
    Result<BrowseNodePage> execute(const RequestContext&, const BrowseSearchCommand&);
    Result<BrowseTrashPage> execute(const RequestContext&, const BrowseTrashCommand&);
    Result<BrowseUserPage> execute(const RequestContext&, const BrowseUsersCommand&);
    Result<InviteListingPage> execute(const RequestContext&, const BrowseInvitesCommand&);
    Result<BrowseUploadPage> execute(const RequestContext&, const BrowseUploadsCommand&);
    Result<UploadHistoryView> execute(const RequestContext&, const GetUploadHistoryCommand&);
    Result<UploadHistoryView> execute(const RequestContext&, const FindUploadHistoryCommand&);
    Result<HistoricalTrashView> execute(const RequestContext&, const GetHistoricalTrashCommand&);
    Result<UploadHistoryVisibility> execute(const RequestContext&, const HideUploadHistoryCommand&);
    Result<NodeDetails> execute(const RequestContext&, const RestoreOriginalPathCommand&, const Principal* batchActor = nullptr);

private:
    BrowseMetadataStore& store_;
    Clock& clock_;
    NodeIdGenerator& nodes_;
};
}  // namespace anof
