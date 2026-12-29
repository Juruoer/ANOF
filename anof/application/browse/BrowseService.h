// 在调用者权限范围内提供分页浏览、上传历史管理和原路径恢复。

#pragma once
#include <anof/application/browse/BrowseCommands.h>
#include <anof/application/ports/HistoryDeletionDispatcher.h>
#include <anof/application/ports/NodeIdGenerator.h>
namespace anof {
/// 在元数据线程分页列出节点、回收站、账户、邀请和上传记录，也处理搜索、管理上传历史和按原路径恢复。
/// 翻页位置只用于继续查询。每次调用重新鉴权并核对查询条件，短事务内不等待网络、文件或其他线程。
class BrowseService {
public:
    BrowseService(BrowseMetadataStore& store, Clock& clock, NodeIdGenerator& nodes)
        : store_(store), clock_(clock), nodes_(nodes) {}

    /// 分页读取指定父目录的直接子项。
    Result<BrowseNodePage> execute(const RequestContext&, const BrowseChildrenCommand&);

    /// 在指定空间内按检索文本查找节点。
    Result<BrowseNodePage> execute(const RequestContext&, const BrowseSearchCommand&);

    /// 按空间列出回收记录，可进一步限定根节点。
    Result<BrowseTrashPage> execute(const RequestContext&, const BrowseTrashCommand&);

    /// 按用户字段排序查询账户列表。
    Result<BrowseUserPage> execute(const RequestContext&, const BrowseUsersCommand&);

    /// 分页读取可见邀请，续页沿用首次查询的状态判断时间。
    Result<InviteListingPage> execute(const RequestContext&, const BrowseInvitesCommand&);

    /// 按上传字段分页查询当前账户的记录。
    Result<BrowseUploadPage> execute(const RequestContext&, const BrowseUploadsCommand&);

    /// 按服务端上传标识读取历史详情。
    Result<UploadHistoryView> execute(const RequestContext&, const GetUploadHistoryCommand&);

    /// 按当前账户的客户端操作号查找原上传任务。
    Result<UploadHistoryView> execute(const RequestContext&, const FindUploadHistoryCommand&);

    /// 删除本人终态上传历史，不干预已发布文件和剩余清理责任。
    Result<void> execute(const RequestContext&, const DeleteUploadHistoryCommand&);

    /// 读取回收记录及删除时保存的路径。
    Result<HistoricalTrashView> execute(const RequestContext&, const GetHistoricalTrashCommand&);

    /// 按回收记录版本尝试恢复到原路径。
    Result<NodeDetails> execute(const RequestContext&, const RestoreOriginalPathCommand&, const Principal* batchActor = nullptr);

private:
    BrowseMetadataStore& store_;
    Clock& clock_;
    NodeIdGenerator& nodes_;
};
}  // namespace anof
