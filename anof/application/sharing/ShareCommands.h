// 定义分享者和访客的输入及回执，敏感值只能随命令移动。
#pragma once
#include <anof/application/RequestContext.h>
#include <anof/application/batch/BatchCommands.h>
#include <anof/application/ports/ShareRepository.h>
#include <anof/domain/identity/AuthenticationSource.h>
#include <anof/domain/sharing/MaskedSharerName.h>
#include <anof/domain/transfer/Preview.h>

namespace anof {
/// 新建独立链接。clientShareId 标识本次创建，不能用节点 ID 去重。
struct CreateShare {
    OperationId clientShareId;
    NodeId node;
    std::optional<ShareDays> expirationDays;
    std::optional<PasswordInput> password;
};
/// 仅在创建成功或授权回看后返回链接秘密。
struct ShareLink {
    ShareInfo share;
    ShareToken token;
};
/// 查询本人列表或按创建键核对结果。按键时不能同时传分页参数。
struct ListShares {
    std::optional<OperationId> clientShareId;
    PageSize limit;
    std::optional<SharePosition> after;
    // 由已认证的游标解出，仅在续页时提供，不能由客户端单独声明。
    std::optional<UserId> cursorOwner{};
};
/// 获取本人单条分享的元数据。
struct GetShare {
    ShareId id;
};
/// 回看链接，不能返回访问密码。
struct RevealShare {
    ShareId id;
};
/// 撤销授权但保留历史。
struct RevokeShare {
    ShareId id;
};
/// 移除链接和历史，不删除文件。
struct DeleteShareHistory {
    ShareId id;
};
/// 批量操作使用互不重复的分享标识。
struct ShareTarget {
    ShareId id;
};
/// 逐条执行撤销或删除，批次停止不回滚已提交的项目。
struct ShareBatch {
    enum class Action { Revoke,
                        Delete };
    Action action;
    BatchItems<ShareTarget> targets;
    BatchStopSignal stop;
};

/// 账户凭据可缺省。提交但无效的凭据不能被转换为匿名。
struct VisitorContext {
    RequestId request;
    std::optional<SessionCredential> account;
};
/// 指定短期凭据的交付方式，不能由 HTTP 回调临时改写。
enum class VisitMode { Cookie,
                       Token };
/// 使用长期链接兑换临时资格。来源由可信入口给出，用于有界限流。
struct OpenShare {
    ShareId id;
    ShareToken token;
    VisitMode mode;
    std::optional<PasswordInput> password;
    AuthenticationSource source;
};
/// 持有指定分享的访问凭据，每次操作均需重新验证。
struct ShareAccess {
    ShareId id;
    VisitToken token;
};
/// 描述本次请求的身份和可见根，不暴露分享者资料。
struct ShareVisit {
    bool member;
    SharedNode root;
    UtcTime expiresAt;
    MaskedSharerName sharerMaskedName{};
};
/// 仅兑换成功时交付临时令牌，浏览器模式只写入受限 Cookie。
struct ShareGrant {
    ShareVisit visit;
    VisitToken token;
};
/// 仅在链接令牌和来源均有效、尚未提供密码时交付，不含访问凭据和节点。
struct SharePasswordChallenge {
    MaskedSharerName sharerMaskedName;
};
/// 只有 ShareGrant 代表成功兑换，挑战不能计访问或签发 Cookie。
using ShareExchange = std::variant<ShareGrant, SharePasswordChallenge>;

/// 保存按提交时的可见内容执行，访客不需要私有节点的版本。
struct SharedNodeTarget {
    NodeId id;
};
/// 短期凭据只用于授权源。接收者和写入权限来自独立的 RequestContext。
struct SaveSharedNodes {
    ShareAccess access;
    NodeId parent;
    BatchItems<SharedNodeTarget> targets;
    BatchStopSignal stop;
};
/// 每项以源 ID 标识，成功分支只返回新根 ID，失败与未执行沿用批量语义。
using SaveSharedNodesReply = BatchReply<NodeId, NodeId>;

/// 认证游标解码后仍须匹配分享、父目录和页大小。
struct ListSharedChildren {
    ShareAccess access;
    NodeId parent;
    PageSize limit;
    std::optional<ChildPosition> after;
};
/// 通过分享读取原文，metadataOnly 表示 HEAD。
struct OpenSharedDownload {
    ShareAccess access;
    NodeId node;
    bool metadataOnly;
    ContentPurpose purpose = ContentPurpose::Attachment;
};
}  // namespace anof
