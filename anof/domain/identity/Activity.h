// 给安全记录和管理审计定义公开范围、多来源排序与续页条件。
#pragma once
#include <anof/core/Clock.h>
#include <anof/core/Page.h>
#include <anof/domain/identity/IdentityEvent.h>
#include <anof/domain/transfer/TransferPolicySettings.h>

#include <chrono>
#include <optional>
#include <variant>

namespace anof {
/// 跨来源归并使用固定编号，不能跟随内部清理轮转顺序变化。
enum class ActivitySource { Identity = 1,
                            Deletion = 2,
                            Policy = 3,
                            Transfer = 4,
                            AccountLimit = 5,
                            Maintenance = 6 };
/// 分类由类型唯一确定，不接受存储层自行组合。
enum class ActivityCategory { Account,
                              Session,
                              Invitation,
                              Quota,
                              Transfer,
                              Maintenance };
/// 两个安全记录入口共用展示字段，但续页不能跨入口复用。
enum class ActivityScope { Self,
                           Member,
                           Admin };
/// 可查询的事件类型。内部文件操作不进入这个集合。
enum class ActivityType { UserRegistered,
                          UserEnabled,
                          UserDisabled,
                          AdministratorPasswordReset,
                          PasswordChanged,
                          DisplayNameChanged,
                          LoginSucceeded,
                          LoginFailed,
                          LoggedOut,
                          SessionRevoked,
                          OtherSessionsRevoked,
                          InviteCreated,
                          InviteRevealed,
                          InviteRevoked,
                          InviteDeleted,
                          PrivateQuotaChanged,
                          ContributionQuotaChanged,
                          PublicQuotaChanged,
                          QuotaDefaultsChanged,
                          DeletionRequested,
                          DeletionCompleted,
                          UploadLimitChanged,
                          RatesChanged,
                          DownloadLimitChanged,
                          RateDefaultsChanged,
                          StorageBudgetChanged,
                          UserLimitChanged,
                          PlanStarted,
                          ActionPrepared,
                          ActionApplied,
                          ActionVerified,
                          PlanCompleted };
/// 每种事件只有一个分类和来源，两种视角独立授权。
struct ActivityRule {
    ActivityType type;
    ActivityCategory category;
    ActivitySource source;
    bool personal;
    bool administrative;
};
inline constexpr ActivityRule kActivityRules[] = {
    { ActivityType::UserRegistered, ActivityCategory::Account, ActivitySource::Identity, true, true },
    { ActivityType::UserEnabled, ActivityCategory::Account, ActivitySource::Identity, true, true },
    { ActivityType::UserDisabled, ActivityCategory::Account, ActivitySource::Identity, true, true },
    { ActivityType::AdministratorPasswordReset, ActivityCategory::Account, ActivitySource::Identity, true, true },
    { ActivityType::PasswordChanged, ActivityCategory::Account, ActivitySource::Identity, true, false },
    { ActivityType::DisplayNameChanged, ActivityCategory::Account, ActivitySource::Identity, true, false },
    { ActivityType::LoginSucceeded, ActivityCategory::Session, ActivitySource::Identity, true, false },
    { ActivityType::LoginFailed, ActivityCategory::Session, ActivitySource::Identity, true, false },
    { ActivityType::LoggedOut, ActivityCategory::Session, ActivitySource::Identity, true, false },
    { ActivityType::SessionRevoked, ActivityCategory::Session, ActivitySource::Identity, true, false },
    { ActivityType::OtherSessionsRevoked, ActivityCategory::Session, ActivitySource::Identity, true, false },
    { ActivityType::InviteCreated, ActivityCategory::Invitation, ActivitySource::Identity, false, true },
    { ActivityType::InviteRevealed, ActivityCategory::Invitation, ActivitySource::Identity, false, true },
    { ActivityType::InviteRevoked, ActivityCategory::Invitation, ActivitySource::Identity, false, true },
    { ActivityType::InviteDeleted, ActivityCategory::Invitation, ActivitySource::Identity, false, true },
    { ActivityType::PrivateQuotaChanged, ActivityCategory::Quota, ActivitySource::Identity, true, true },
    { ActivityType::ContributionQuotaChanged, ActivityCategory::Quota, ActivitySource::Identity, true, true },
    { ActivityType::PublicQuotaChanged, ActivityCategory::Quota, ActivitySource::Identity, false, true },
    { ActivityType::QuotaDefaultsChanged, ActivityCategory::Quota, ActivitySource::Identity, false, true },
    { ActivityType::DeletionRequested, ActivityCategory::Account, ActivitySource::Deletion, true, true },
    { ActivityType::DeletionCompleted, ActivityCategory::Account, ActivitySource::Deletion, true, true },
    { ActivityType::UploadLimitChanged, ActivityCategory::Transfer, ActivitySource::Policy, true, true },
    { ActivityType::RatesChanged, ActivityCategory::Transfer, ActivitySource::Policy, true, true },
    { ActivityType::DownloadLimitChanged, ActivityCategory::Transfer, ActivitySource::Policy, true, true },
    { ActivityType::RateDefaultsChanged, ActivityCategory::Transfer, ActivitySource::Policy, false, true },
    { ActivityType::StorageBudgetChanged, ActivityCategory::Quota, ActivitySource::Transfer, false, true },
    { ActivityType::UserLimitChanged, ActivityCategory::Account, ActivitySource::AccountLimit, false, true },
    { ActivityType::PlanStarted, ActivityCategory::Maintenance, ActivitySource::Maintenance, false, true },
    { ActivityType::ActionPrepared, ActivityCategory::Maintenance, ActivitySource::Maintenance, false, true },
    { ActivityType::ActionApplied, ActivityCategory::Maintenance, ActivitySource::Maintenance, false, true },
    { ActivityType::ActionVerified, ActivityCategory::Maintenance, ActivitySource::Maintenance, false, true },
    { ActivityType::PlanCompleted, ActivityCategory::Maintenance, ActivitySource::Maintenance, false, true },
};
/// 标识一个来源内已提交且不可复用的序号。
using ActivitySequence = Quantity<struct ActivitySequenceTag, 1>;
/// 时间相同的不同来源可有相同序号，三个分量必须一起传递。
struct ActivityPosition {
    UtcTime at;
    ActivitySource source;
    ActivitySequence sequence;
    /// 判断左项在结果中是否严格先于右项，不对时间或序号取负。
    bool precedes(const ActivityPosition& other) const noexcept {
        if (at != other.at) return at > other.at;
        if (source != other.source) return source < other.source;
        return sequence.value() > other.sequence.value();
    }
};
/// 四位公历年份能表示的 UTC 区间。直接比较微秒，不能对极端输入先做时区运算。
inline bool validActivityTime(UtcTime at) noexcept {
    constexpr UtcTime first{ std::chrono::seconds{ -62135596800LL } };  // 0001-01-01
    constexpr UtcTime end{ std::chrono::seconds{ 253402300800LL } };    // 10000-01-01
    return at >= first && at < end;
}

/// 由应用在当前快照内构造，target 只用于管理员指定账户，related 只用于管理事件筛选。
struct ActivityBinding {
    InstanceId instance;
    UserId viewer;
    ActivityScope scope;
    std::optional<UserId> target, related;
    std::optional<ActivityCategory> category;
    std::optional<ActivityType> type;
    std::optional<UtcTime> from, to;
    PageSize limit = PageSize::from(50).value();

    /// 同时约束视角、分类、具体类型和续页来源，拒绝没有任何合法类型的组合。
    bool valid(std::optional<ActivitySource> source = {}) const noexcept {
        if (scope != ActivityScope::Self && scope != ActivityScope::Member && scope != ActivityScope::Admin) return false;
        if ((scope == ActivityScope::Member) != target.has_value() || (scope != ActivityScope::Admin && related) ||
            (from && !validActivityTime(*from)) || (to && !validActivityTime(*to)) || (from && to && *from >= *to)) return false;
        for (auto rule : kActivityRules) {
            if ((scope == ActivityScope::Admin ? rule.administrative : rule.personal) &&
                (!source || *source == rule.source) && (!type || *type == rule.type) && (!category || *category == rule.category)) return true;
        }
        return false;
    }
    /// 时间区间左闭右开，保留期恰好到达界线的行仍可见。
    bool includes(UtcTime at, UtcTime cutoff) const noexcept {
        return validActivityTime(at) && at >= cutoff && (!from || at >= *from) && (!to || at < *to);
    }
};

/// 由接入层验签后传入，应用层仍须比对当前授权范围及全部筛选。
struct ActivityCursor {
    ActivityBinding binding;
    ActivityPosition after;
    /// 不要求定位行仍存在，也不把动态保留期限固定在第一页。
    bool matches(const ActivityBinding& b) const noexcept {
        return b.valid(after.source) && b.includes(after.at, UtcTime::min()) && binding.instance == b.instance &&
               binding.viewer == b.viewer && binding.scope == b.scope && binding.target == b.target && binding.related == b.related &&
               binding.category == b.category && binding.type == b.type && binding.from == b.from && binding.to == b.to && binding.limit == b.limit;
    }
};

/// 已注销目标仍可核对事件类型和模式，来源整体移除。
struct LoginDetail {
    CredentialMode mode;
    std::optional<LoginOrigin> origin;
};
/// 管理视角区分交互账户、匿名注册、离线和后台操作。
enum class ActivityActor { User,
                           Registration,
                           LocalOperator,
                           System };
/// 只公开维护结果，不携带内部资源定位和错误证据。
enum class RepairOutcome { NotStarted,
                           Confirmed,
                           Unknown };
/// 两侧都能查看的个人设置变更。
using QuotaChangeDetail = SettingChange<QuotaDelta>;
/// 缺省值表示恢复继承，不能折算成当前默认值。
using ConcurrencyChangeDetail = SettingChange<std::optional<TransferCount>>;
using RateChangeDetail = SettingChange<TransferRateOverrides>;
/// 个人记录不携带邀请标识或管理员资料。
using SecurityDetail = std::variant<std::monostate, LoginDetail, SessionCount, QuotaChangeDetail, ConcurrencyChangeDetail, RateChangeDetail>;
/// 管理记录不能承载登录地址、会话标识或登录客户端。
using AuditDetail = std::variant<std::monostate, InviteId, QuotaChangeDetail, SettingChange<QuotaDefaults>, SettingChange<ByteCount>,
                                 SettingChange<UserLimit>, ConcurrencyChangeDetail, RateChangeDetail, RepairOutcome>;
/// 返回给成员或查询该成员的管理员的单条安全记录。
struct SecurityEvent {
    ActivityPosition position;
    ActivityType type;
    SecurityDetail details;
};
/// 管理操作的主体和目标分别保存，避免把受影响的账户误认为操作者。
struct AdminAuditEvent {
    ActivityPosition position;
    ActivityType type;
    ActivityActor actor;
    std::optional<UserId> actorId, subjectId;
    AuditDetail details;
};
}  // namespace anof
