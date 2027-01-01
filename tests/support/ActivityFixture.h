// 控制时间、身份与异步提交顺序，允许模拟排队拒绝和迟到通知。
#pragma once
#include <anof/application/ports/ActivityDispatcher.h>

#include <functional>
#include <utility>

namespace anof::testing {
/// 两个不同账户可共享时间戳，失效凭据不对应任何测试用户。
struct ActivityFixture final : Clock, ActivityDispatcher {
    UtcTime instant{ std::chrono::seconds{ 1800000000 } };
    UtcTime now() const override { return instant; }
    InstanceId instance = InstanceId::parse("00000000-0000-4000-8000-000000000001").value();
    UserId first = UserId::parse("00000000-0000-4000-8000-000000000002").value();
    UserId second = UserId::parse("00000000-0000-4000-8000-000000000003").value();
    RequestId request = RequestId::parse("00000000-0000-4000-8000-000000000004").value();
    RequestContext invalid{ { SessionDigest({}), CredentialMode::Bearer }, request };
    LoginOrigin desktop{ AuthenticationSource::ipv4({ 192, 0, 2, 1 }), { ClientName::parse("Desktop").value(), ClientPlatform::Linux } };
    LoginOrigin unknown{ AuthenticationSource::ipv6({ 0x20, 1, 0xd, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 }), {} };

    template <class C, class T>
    using Handler = std::function<TaskSubmission(RequestContext, C, Completion<T>)>;
    Handler<SecurityEventsCommand, SecurityEventPage> security;
    Handler<AuditEventsCommand, AdminAuditPage> audit;
    Handler<StorageStatisticsCommand, StorageComposition> stats;
    TaskSubmission submit(RequestContext c, SecurityEventsCommand q, Completion<SecurityEventPage> cb) override {
        if (!security) return SubmitError::QueueFull;
        return security(c, std::move(q), std::move(cb));
    }
    TaskSubmission submit(RequestContext c, AuditEventsCommand q, Completion<AdminAuditPage> cb) override {
        if (!audit) return SubmitError::QueueFull;
        return audit(c, std::move(q), std::move(cb));
    }
    TaskSubmission submit(RequestContext c, StorageStatisticsCommand q, Completion<StorageComposition> cb) override {
        if (!stats) return SubmitError::QueueFull;
        return stats(c, q, std::move(cb));
    }
};
}  // namespace anof::testing
