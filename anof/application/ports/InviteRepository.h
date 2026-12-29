// 提供邀请的查找、签发登记、注册消耗和撤销操作。

#pragma once

#include <anof/domain/identity/Invite.h>

namespace anof {
/// 查询邀请的使用状态，是否可兑换还取决于当前时刻。
class InviteReader {
public:
    virtual ~InviteReader() = default;

    /// 按邀请标识查询可用信息，读取结果不包含明文。
    virtual Result<std::optional<InviteInfo>> find(InviteId) = 0;
};

/// 在注册事务中维护使用次数，并支持签发与撤销。
class InviteRepository : public InviteReader {
public:
    /// 登记可供注册使用的新邀请。
    /// 必须同时保存受保护的邀请码，仅有摘要时拒绝插入。
    virtual Result<void> insert(const NewInvite&) = 0;

    /// 条件增次数；未知/删除/到期/撤销/耗尽统一 InviteUnavailable。注册失败须同事务回滚。
    virtual Result<InviteInfo> consume(const InviteDigest&, UtcTime) = 0;

    /// 已撤销为 false且保留原时间；未知或已删除的 ID 为 NotFound，不删除历史。
    /// 首次撤销时间=max(原始观测UTC, createdAt)，不改变consume的原始UTC到期判断。
    virtual Result<bool> revoke(InviteId, UtcTime) = 0;
};
}  // namespace anof
