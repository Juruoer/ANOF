#pragma once

#include <anof/core/Clock.h>
#include <anof/core/Id.h>
#include <anof/core/Page.h>
#include <anof/domain/identity/IdentityValues.h>

#include <algorithm>
#include <array>
#include <optional>

namespace anof {
struct InviteInfo {
    InviteId id;
    UserId createdBy;
    UtcTime createdAt;
    UtcTime expiresAt;
    InviteUseLimit maxUses;
    InviteUseCount usedCount;
    std::optional<UtcTime> revokedAt;
};
enum class InviteStatusRank : std::int64_t { Valid = 0, Exhausted = 1, Expired = 2, Revoked = 3 };
inline InviteStatusRank inviteStatusRank(const InviteInfo& invite, UtcTime asOf) noexcept {
    if (invite.revokedAt) return InviteStatusRank::Revoked;
    if (invite.expiresAt <= asOf) return InviteStatusRank::Expired;
    if (invite.usedCount.value() >= invite.maxUses.value()) return InviteStatusRank::Exhausted;
    return InviteStatusRank::Valid;
}

// Encoded as one version byte, a random nonce and the authenticated 55-byte token.
class SealedInvite {
public:
    static constexpr std::uint8_t version = 1;
    static constexpr std::size_t nonceSize = 24;
    static constexpr std::size_t tokenSize = 55;
    static constexpr std::size_t tagSize = 16;
    using Bytes = std::array<std::uint8_t, 1 + nonceSize + tokenSize + tagSize>;

    static Result<SealedInvite> from(const Bytes& bytes) {
        if (bytes.front() != version) return ErrorCode::IntegrityError;
        return SealedInvite(bytes);
    }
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

struct NewInvite {
    InviteInfo info;
    InviteDigest digest;
    std::optional<SealedInvite> sealed;

    NewInvite(InviteInfo metadata, InviteDigest hash, SealedInvite payload)
        : info(metadata), digest(hash), sealed(payload) {}
};
}  // namespace anof
