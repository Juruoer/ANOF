// 提供身份与邀请用例，将密码计算前后的元数据阶段分开。

#pragma once
#include <anof/application/identity/IdentityCommands.h>
#include <anof/application/ports/CredentialIssuer.h>
#include <anof/application/ports/HistoryDeletionDispatcher.h>
#include <anof/application/ports/IdentityIdGenerator.h>
#include <anof/application/ports/InviteHistoryDispatcher.h>
#include <anof/application/ports/InviteProtection.h>
#include <anof/application/ports/InviteTokenCodec.h>
#include <anof/application/ports/MetadataStore.h>
#include <anof/application/ports/SessionManagementDispatcher.h>

namespace anof {
/// 处理注册、登录、会话和邀请管理，并查询当前用户可见的空间与节点。
/// 元数据线程先提取登录快照，口令线程完成验密后再交回元数据线程复核并签发会话。
/// 两个阶段之间只传递自有数据，不保留事务或仓储引用。
class IdentityService {
public:
    IdentityService(MetadataStore& store, Clock& clock, IdentityIdGenerator& ids, CredentialIssuer& issuer, InviteTokenCodec& invites,
                    const InviteProtection* protection, SessionSettings sessions = {})
        : store_(store), clock_(clock), ids_(ids), issuer_(issuer), invites_(invites), protection_(protection), sessions_(sessions) {}

    /// 按登录名准备验密快照，未找到用户时返回空值。
    /// 只读取验密材料。快照返回后不再占用读事务，调用者在密码线程完成计算。
    Result<std::optional<PasswordSnapshot>> prepareLogin(const LoginName& login);

    /// 传回同一次登录的快照和验密结果。签发会话前会重查身份，旧快照不能授予新权限。
    Result<LoginResult> completeLogin(RequestId, const LoginCommand&, const std::optional<PasswordSnapshot>&, bool verified);

    /// 接收已算好的密码摘要，在同一事务中消耗邀请并创建账户和私有空间。
    Result<UserProfile> registerUser(RequestId, const RegisterCommand&, EncodedPasswordHash);

    /// 单次最多清除一页失效会话，剩余记录由后续轮次处理。
    Result<void> cleanupSessions();

    /// 列出本人有效登录，保留超过新签发上限的旧会话。
    Result<ActiveSessionList> execute(const RequestContext&, ListSessionsCommand);
    /// 撤销另一条有效登录，不允许指定当前会话。
    Result<void> execute(const RequestContext&, RevokeSessionCommand);
    /// 一次撤销其余有效登录，零变化仍成功。
    Result<void> execute(const RequestContext&, RevokeOtherSessionsCommand);

    /// 撤销本次请求使用的会话。
    Result<void> execute(const RequestContext&, LogoutCommand);

    /// 读取当前会话对应的账户。
    Result<CurrentUserView> execute(const RequestContext&, GetMeCommand);

    /// 读取仍可回看的邀请码明文。
    Result<RevealedInvite> execute(const RequestContext&, RevealInviteCommand);

    /// 删除任意状态的邀请，批量调用时还须匹配首次授权的管理员。
    Result<void> execute(const RequestContext&, DeleteInviteCommand, const Principal* batchActor = nullptr);

    /// 按指定使用次数和期限签发邀请码。
    Result<CreatedInvite> execute(const RequestContext&, CreateInviteCommand);

    /// 使指定邀请失效，保留历史记录。
    Result<void> execute(const RequestContext&, RevokeInviteCommand, const Principal* batchActor = nullptr);

    /// 列出当前身份可访问的空间。
    Result<std::vector<SpaceView>> execute(const RequestContext&, ListSpacesCommand);

    /// 读取指定节点的元数据，不读取文件正文。
    Result<NodeDetails> execute(const RequestContext&, GetNodeCommand);

private:
    /// 在一个写事务中复验凭据、撤销目标并按实际变化写审计。空目标表示全部其他会话。
    Result<void> revoke(const RequestContext&, std::optional<SessionId> target);
    MetadataStore& store_;
    Clock& clock_;
    IdentityIdGenerator& ids_;
    CredentialIssuer& issuer_;
    InviteTokenCodec& invites_;
    const InviteProtection* protection_;
    SessionSettings sessions_;
};
}  // namespace anof
