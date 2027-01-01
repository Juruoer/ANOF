// 把查询绑定到鉴权快照，把错误密码采样绑定到原验密版本。
#pragma once
#include <anof/domain/drive/StorageComposition.h>
#include <anof/domain/drive/TreePolicy.h>
#include <anof/domain/identity/Activity.h>
#include <anof/domain/identity/User.h>

namespace anof {
/// 应用复核游标及授权后才能提交查询，所有来源共用预算和保留界线。
struct ActivityQuery {
    ActivityBinding binding;
    std::optional<ActivityPosition> after;
    UtcTime cutoff;
    QueryBudget budget;
};

/// 由 MetadataReadSnapshot 提供的扩展，超出预算应释放查询资源并返回 QueryLimitExceeded。
class ActivityReader {
public:
    virtual ~ActivityReader() = default;
    /// Self 根据 viewer 筛选，Member 仅查指定目标，注销后隐去登录来源。
    virtual Result<Page<SecurityEvent, ActivityPosition>> securityEvents(const ActivityQuery&) = 0;
    /// 仅 Admin 视角，相关用户同时匹配操作者和目标时只计一次。
    virtual Result<Page<AdminAuditEvent, ActivityPosition>> auditEvents(const ActivityQuery&) = 0;
    /// 读取完整存储组成，不能在快照外读取文件或刷新其他账本。
    virtual Result<StorageComposition> storageComposition(UtcTime sampledAt, QueryBudget) = 0;
};

/// 匿名验密任务只传原账户标识及版本，不持有密码、散列或会话凭据。
struct FailedLoginSample {
    UserId subject;
    PasswordExpectation expected;
    RequestId request;
    UtcTime occurredAt;
    LoginFact login;
};

/// 由 MetadataTransaction 的 identityAudit() 额外实现，仅供通过采样门槛的后台任务调用。
class FailedLoginRepository {
public:
    virtual ~FailedLoginRepository() = default;
    /// 同一事务内复核启用状态和版本再追加。账户变化返回 false，由调用者决定提交。
    virtual Result<bool> appendIfCurrent(const FailedLoginSample&) = 0;
};

/// 身份执行器的独立失败采样入口，接纳不保证落库，不能影响原登录结果。
class FailedLoginSink {
public:
    virtual ~FailedLoginSink() = default;
    /// 非阻塞。窗口重复、满载或停机时丢弃，已接纳任务不重试未知提交。
    virtual void offer(FailedLoginSample) noexcept = 0;
};
}  // namespace anof
