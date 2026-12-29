// 将分享管理和访问请求投递给有界执行器，文件读取复用普通下载流。
#pragma once
#include <anof/application/ports/TransferDispatcher.h>
#include <anof/application/sharing/ShareCommands.h>

namespace anof {
/// 在所属事件循环提交自有命令。拒绝无回调，接纳后只延后通知一次。
/// 取消不表示事务回滚，提交结果不明时须按创建键查询。
class ShareManagementDispatcher {
public:
    virtual ~ShareManagementDispatcher() = default;
    /// 为本人创建独立分享。
    virtual TaskSubmission submit(RequestContext, CreateShare, Completion<ShareLink>) = 0;
    /// 按所有者和位置读取历史。
    virtual TaskSubmission submit(RequestContext, ListShares, Completion<Page<ShareInfo, SharePosition>>) = 0;
    /// 查询单项管理信息。
    virtual TaskSubmission submit(RequestContext, GetShare, Completion<ShareInfo>) = 0;
    /// 审计提交成功后才返回原链接。
    virtual TaskSubmission submit(RequestContext, RevealShare, Completion<ShareLink>) = 0;
    /// 禁止后续访问，保留已获准的单次读取。
    virtual TaskSubmission submit(RequestContext, RevokeShare, Completion<void>) = 0;
    /// 删除记录，不影响同一节点上的其他分享。
    virtual TaskSubmission submit(RequestContext, DeleteShareHistory, Completion<void>) = 0;
    /// 按输入顺序交付批量撤销或删除结果。
    virtual TaskSubmission submit(RequestContext, ShareBatch, Completion<BatchReply<ShareId>>) = 0;
};

/// 同一入口组合分享管理与访客操作，访客凭据不能用于管理。
class ShareDispatcher : public ShareManagementDispatcher {
public:
    using ShareManagementDispatcher::submit;
    /// 兑换短期访问资格，按需在口令线程验密。
    virtual TaskSubmission submit(VisitorContext, OpenShare, Completion<ShareGrant>) = 0;
    /// 重新核对当前分享及登录身份。
    virtual TaskSubmission submit(VisitorContext, ShareAccess, Completion<ShareVisit>) = 0;
    /// 只列出授权目录的直接子项。
    virtual TaskSubmission submit(VisitorContext, ListSharedChildren, Completion<Page<SharedNode, ChildPosition>>) = 0;
    /// 取得本次 HEAD 或 GET 所需的内容描述及流。
    virtual TaskSubmission submit(VisitorContext, OpenSharedDownload, Completion<OpenedDownload>) = 0;
    /// writer 首次接收非零正文时最多调用一次。拥塞时允许丢弃。
    virtual void downloadStarted(ShareId) noexcept = 0;
};
}  // namespace anof
