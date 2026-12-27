// 为邀请历史用例组合可控时间、密文与调度结果。

#pragma once

#include <anof/application/ports/InviteHistoryDispatcher.h>
#include <anof/application/ports/InviteHistoryRepository.h>
#include <anof/application/ports/InviteProtection.h>

namespace anof::testing {
/// 控制邀请有效期边界及时间回拨。
struct InviteClock final : Clock {
    UtcTime time{ std::chrono::seconds{ 1700000000 } };
    UtcTime now() const override { return time; }
};

/// Structural repository sample only. Authentication tests must use a real InviteProtection.
struct InviteSample {
    UserId admin = UserId::parse("00000000-0000-4000-8000-000000000001").value();
    InviteId id = InviteId::parse("00000000-0000-4000-8000-000000000002").value();
    RequestId request = RequestId::parse("00000000-0000-4000-8000-000000000003").value();
    InviteClock clock;

    /// 构造具有指定身份和生命周期的邀请记录。
    NewInvite invitation() const {
        return { { id, admin, clock.now(), clock.now() + std::chrono::hours(1), InviteUseLimit::from(2).value(), InviteUseCount{}, {} }, InviteDigest(InviteDigest::Bytes{ 1 }), payload() };
    }

    /// 准备回看所需的测试载荷。
    SealedInvite payload() const {
        return SealedInvite::from(SealedInvite::Bytes{ SealedInvite::version, 42 }).value();
    }

    /// Equal timestamps force pagination to use the ID tie-breaker.
    NewInvite pageRow(std::uint8_t index) const {
        auto row = invitation();
        auto uuid = id.toString();
        constexpr char hex[] = "0123456789abcdef";
        uuid[0] = hex[index >> 4];
        uuid[1] = hex[index & 15];
        row.info.id = InviteId::parse(uuid).value();
        row.digest = InviteDigest(InviteDigest::Bytes{ 2, index });
        row.sealed = SealedInvite::from(SealedInvite::Bytes{ SealedInvite::version, 43, index }).value();
        return row;
    }
};

/// Tests can revoke a session, hide the row or fail decryption between the two snapshots.
struct InviteProtectionFixture final : InviteProtection {
    InstanceId owner = InstanceId::parse("00000000-0000-4000-8000-000000000010").value();
    InviteKeyId fingerprint{ { 1 } };
    std::function<Result<SealedInvite>(InviteId, const SecretToken&, const InviteDigest&)> onSeal;
    std::function<Result<SecretToken>(InviteId, const SealedInvite&, const InviteDigest&)> onOpen;

    InstanceId instance() const noexcept override { return owner; }
    InviteKeyId keyId() const noexcept override { return fingerprint; }
    Result<SealedInvite> seal(InviteId id, const SecretToken& token, const InviteDigest& digest) const override {
        return onSeal(id, token, digest);
    }
    Result<SecretToken> open(InviteId id, const SealedInvite& payload, const InviteDigest& digest) const override {
        return onOpen(id, payload, digest);
    }
};

/// The handlers own accepted completions and choose when to retire them.
struct InviteHistoryDispatcherFixture final : InviteHistoryDispatcher {
    /// 由测试决定是否受理邀请操作及如何完成。
    template <class Command, class Value>
    using Handler = std::function<TaskSubmission(RequestContext, Command, Completion<Value>)>;

    Handler<RevealInviteCommand, RevealedInvite> reveal;
    Handler<HideInviteCommand, InviteVisibility> hide;
    Handler<HideInvitesBatch, BatchReply<InviteId>> batch;

    TaskSubmission submit(RequestContext ctx, RevealInviteCommand cmd, Completion<RevealedInvite> done) override {
        return reveal(std::move(ctx), cmd, std::move(done));
    }
    TaskSubmission submit(RequestContext ctx, HideInviteCommand cmd, Completion<InviteVisibility> done) override {
        return hide(std::move(ctx), cmd, std::move(done));
    }
    TaskSubmission submit(RequestContext ctx, HideInvitesBatch cmd, Completion<BatchReply<InviteId>> done) override {
        return batch(std::move(ctx), std::move(cmd), std::move(done));
    }
};
}  // namespace anof::testing
