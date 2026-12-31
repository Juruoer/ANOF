// 管理本进程的访问资格。短令牌只证明曾兑换过链接，每次请求仍须核对当前授权。
#pragma once
#include <anof/application/ports/MetadataStore.h>
#include <anof/application/ports/ShareProtection.h>
#include <anof/application/sharing/ShareCommands.h>

#include <map>

namespace anof {
/// 每实例仅由元数据线程访问，连接重开不清空。过期项在下次签发时回收。
class VisitSessions {
public:
    /// 两层上限均不驱逐有效会话，摘要碰撞不覆盖原绑定。
    Result<void> insert(VisitDigest, ShareId, UtcTime now, UtcTime expires);
    /// 已确认撤销或删除的链接不再占用会话容量。
    void forget(ShareId);
    /// 令牌不能跨链接使用。到期边界已不再有效。
    Result<UtcTime> deadline(VisitDigest, ShareId, UtcTime now) const;

private:
    struct Session {
        ShareId share;
        UtcTime expires;
    };
    std::map<std::array<std::uint8_t, 32>, Session> rows_;
};

/// 验密期间保留的自有快照。不能凭此结果直接签发令牌。
struct VisitPreparation {
    std::optional<UserId> viewer;
    ShareDigest digest;
    std::optional<EncodedPasswordHash> password;
};

/// 当前快照中的访客身份。匿名没有账户额度，也不能继承分享者身份。
struct Viewer {
    std::optional<UserId> user;
    UtcTime expires;
};

/// 借用元数据线程的密钥和会话表。验密和文件读取均在方法返回、事务结束后进行。
class VisitorService {
public:
    VisitorService(MetadataStore& store, Clock& clock, const ShareProtection& keys, VisitSessions& sessions, SharingSettings settings)
        : store_(store), clock_(clock), keys_(keys), sessions_(sessions), settings_(settings) {}
    /// 确认长期令牌和可见范围，再决定是否需要密码。
    Result<VisitPreparation> prepare(const VisitorContext&, const OpenShare&);
    /// 重读有效性、身份和密码版本，只有签发成功才占用会话名额。
    Result<ShareExchange> grant(const VisitorContext&, const OpenShare&, const VisitPreparation&, bool verified);
    /// 读取当前根信息，不延长访问期限。
    Result<ShareVisit> execute(const VisitorContext&, const ShareAccess&);
    /// 每页重新检查父节点是否仍处于授权范围。
    Result<Page<SharedNode, ChildPosition>> execute(const VisitorContext&, const ListSharedChildren&);
    /// 核对当前连接的实例绑定与短期凭据。调用者仍须通过同一快照的 resolve 验证根和所选节点。
    Result<UtcTime> validateAccess(SettingsReader&, ShareReader&, const ShareAccess&, UtcTime) const;
    /// 下载在同一快照内继续调用 resolve 和核对 Blob，禁止跨事务沿用此结果。
    Result<Viewer> authenticate(MetadataReadSnapshot&, const VisitorContext&, const ShareAccess&, UtcTime);

private:
    MetadataStore& store_;
    Clock& clock_;
    const ShareProtection& keys_;
    VisitSessions& sessions_;
    SharingSettings settings_;
};

/// 近似计数单独提交。失败不影响已获准的访问，调用者不得重试未知提交。
Result<void> observeShare(MetadataStore&, ShareId, ShareObservation);
}  // namespace anof
