// 记录邀请的使用次数、到期和撤销信息，供注册时判断能否继续使用。

#pragma once

#include <anof/core/Clock.h>
#include <anof/core/Id.h>
#include <anof/core/Page.h>
#include <anof/domain/identity/IdentityValues.h>

#include <algorithm>
#include <array>
#include <optional>

namespace anof {
/// 提供邀请使用情况及时间信息，不携带邀请码明文。
struct InviteInfo {
    InviteId id;
    UserId createdBy;
    UtcTime createdAt;
    UtcTime expiresAt;
    InviteUseLimit maxUses;
    InviteUseCount usedCount;
    std::optional<UtcTime> revokedAt;
};

/// 按给定时刻推导邀请列表的排序分组。
enum class InviteStatusRank : std::int64_t { Valid = 0,
                                             Exhausted = 1,
                                             Expired = 2,
                                             Revoked = 3 };

/// 多种条件可以同时成立。撤销优先于过期，过期优先于次数耗尽，列表与单项判断须保持一致。
inline InviteStatusRank inviteStatusRank(const InviteInfo& invite, UtcTime asOf) noexcept {
    if (invite.revokedAt) return InviteStatusRank::Revoked;
    if (invite.expiresAt <= asOf) return InviteStatusRank::Expired;
    if (invite.usedCount.value() >= invite.maxUses.value()) return InviteStatusRank::Exhausted;
    return InviteStatusRank::Valid;
}

/// 编码依次包含版本字节、随机 nonce 和带认证保护的 55 字节令牌。
class SealedInvite {
public:
    static constexpr std::uint8_t version = 1;
    static constexpr std::size_t nonceSize = 24;
    static constexpr std::size_t tokenSize = 55;
    static constexpr std::size_t tagSize = 16;
    /// 按版本、随机数、密文和认证标签排列的固定长度记录。
    using Bytes = std::array<std::uint8_t, 1 + nonceSize + tokenSize + tagSize>;

    /// 按密文版本检查固定长度记录，不执行解密。
    static Result<SealedInvite> from(const Bytes& bytes) {
        if (bytes.front() != version) return ErrorCode::IntegrityError;
        return SealedInvite(bytes);
    }

    /// 从外部缓冲区复制并检查长度和版本，认证留给解封步骤。
    static Result<SealedInvite> decode(const std::uint8_t* data, std::size_t size) {
        Bytes bytes{};
        if (!data || size != bytes.size()) return ErrorCode::IntegrityError;
        std::copy_n(data, size, bytes.begin());
        return from(bytes);
    }
    const Bytes& bytes() const noexcept { return bytes_; }

private:
    explicit SealedInvite(const Bytes& bytes) : bytes_(bytes) {}
    Bytes bytes_;
};

/// 登记邀请时将使用规则、检索摘要和受保护的回看数据一起提交。
struct NewInvite {
    InviteInfo info;
    InviteDigest digest;
    std::optional<SealedInvite> sealed;

    NewInvite(InviteInfo metadata, InviteDigest hash, SealedInvite payload)
        : info(metadata), digest(hash), sealed(payload) {}
};
}  // namespace anof
