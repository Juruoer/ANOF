// 声明下载前的身份、节点及内容关联检查。

#pragma once
#include <anof/application/ports/TransferMetadataStore.h>
#include <anof/application/sharing/VisitorService.h>
#include <anof/application/transfer/TransferCommands.h>
#include <anof/domain/transfer/TransferPolicySettings.h>
namespace anof {
/// 将获准下载的账户、所选文件和接纳策略绑定到同一次准备结果。
struct DownloadGrant {
    // 空值仅用于匿名分享，所有匿名链接共用一个池。
    std::optional<UserId> user;
    DownloadDescriptor descriptor;
    TransferAdmissionPolicy policy{};
};

/// 单一只读快照内授权并复制描述；返回后不保留事务或文件句柄。
Result<DownloadGrant> prepareDownload(TransferMetadataStore&, Clock&, const RequestContext&, NodeId, const TransferPolicySettings& = {});
/// 分享资格只授权当前子树。文件归属和访客策略必须与范围检查取自同一快照。
Result<DownloadGrant> prepareSharedDownload(TransferMetadataStore&, Clock&, VisitorService&, const VisitorContext&, const OpenSharedDownload&, const TransferPolicySettings&, const SharingSettings&);
}  // namespace anof
