// 在同一元数据快照中查询分享、复验访问范围，并随业务事务维护授权和审计。
#pragma once
#include <anof/core/Page.h>
#include <anof/domain/sharing/Share.h>
#include <anof/domain/sharing/ShareSecrets.h>

namespace anof {
/// 只有兑换和授权回看才需加载的材料。恢复历史没有凭据，不能以空令牌代替。
struct ShareCredentials {
    ShareDigest digest;
    SealedShare sealed;
    std::optional<EncodedPasswordHash> password;
};

/// 按创建时间降序、分享 ID 升序定位下一页。
struct SharePosition {
    UtcTime createdAt;
    ShareId id;
};
/// 与业务结果无关的近似使用事件，不带访客身份。
enum class ShareObservation { Visit,
                              Download };

/// 在当前读快照或写事务上借用。不得用另一个连接查找父链或凭据。
/// 所有者操作由用例核对 owner，访客必须再调用 resolve 检查实时访问范围。
class ShareReader {
public:
    virtual ~ShareReader() = default;
    /// 核对在线保护对象与启动时确认的实例绑定。
    virtual Result<ShareKeyId> shareKeyId() = 0;
    /// 读取含失效历史的记录，不返回秘密。
    virtual Result<std::optional<ShareInfo>> findShare(ShareId) = 0;
    /// 在本人保留的记录内精确查找创建键。
    virtual Result<std::optional<ShareInfo>> findShareByKey(UserId, OperationId) = 0;
    /// 取出自有的凭据快照，事务外验密后须再次核对授权。
    virtual Result<std::optional<ShareCredentials>> credentials(ShareId) = 0;
    /// 分页读取本人记录。失效原因和期限由当前时间及持久状态共同判定。
    virtual Result<Page<ShareInfo, SharePosition>> listShares(UserId, PageSize, std::optional<SharePosition>) = 0;
    /// 以创建准入使用的条件统计本人及实例活动名额。
    virtual Result<ShareCounts> shareCounts(UserId, UtcTime) = 0;
    /// 同一快照核对有效性、所有者、私有空间及活动祖先链。无权与越界均返回 NotFound。
    virtual Result<SharedNode> resolve(ShareId, NodeId, UtcTime) = 0;
    /// 在 resolve 的相同限制下按名称字节和 ID 分页，不返回根以上的信息。
    virtual Result<Page<SharedNode, ChildPosition>> children(ShareId, NodeId, UtcTime, PageSize, std::optional<ChildPosition>) = 0;
};

/// 随当前元数据写事务维护链接。管理操作连同审计写入，不在仓储内部提交。
/// 实现必须在写入时检查预期所有者、目标和名额，未完成的变更随事务回滚。
class ShareRepository : public ShareReader {
public:
    /// 原子登记独立链接及凭据。创建键冲突优先于活动限额。
    virtual Result<void> createShare(const ShareInfo&, const ShareCredentials&, const SharingSettings&, RequestId) = 0;
    /// 在已复核的回看事务中追加审计，禁止保存原码。
    virtual Result<void> recordReveal(UserId, ShareId, RequestId, UtcTime) = 0;
    /// 返回是否首次撤销。重复操作不能重置失效时间。
    virtual Result<bool> revokeShare(UserId, ShareId, RequestId, UtcTime) = 0;
    /// 删除历史与凭据，仍有效的链接同时终止授权。
    virtual Result<void> deleteShare(UserId, ShareId, RequestId, UtcTime) = 0;
    /// 回收根或祖先前，在树关系仍完整的同一事务内撤销整个子树上的链接。
    virtual Result<void> revokeSubtree(NodeId, UtcTime) = 0;
    /// 受理注销时终止该用户全部授权，不依赖清理任务何时结束。
    virtual Result<void> revokeOwner(UserId, UtcTime) = 0;
    /// 仅更新仍存在的记录，迟到通知不插入新行。
    virtual Result<void> observe(ShareId, ShareObservation) = 0;
    /// 每轮合计最多处理 limit 条自然到期和历史删除。
    virtual Result<std::size_t> maintainShares(UtcTime, ShareDays retention, PageSize limit) = 0;
};
}  // namespace anof
