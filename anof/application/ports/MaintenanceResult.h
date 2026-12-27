// 区分离线维护失败的阶段与操作结果，保留调用身份和现场产物的位置。

#pragma once
#include <anof/domain/maintenance/MaintenanceValues.h>

#include <filesystem>
#include <utility>

namespace anof {
/// 标识维护失败发生的阶段，供判断应检查哪个产物。
enum class MaintenanceStage { Validate,
                              AcquireLocks,
                              Capture,
                              Inspect,
                              Plan,
                              PreserveOriginal,
                              Recover,
                              Export,
                              Normalize,
                              Copy,
                              Verify,
                              Publish,
                              Report };

/// 维护错误类别，提交未知和发布未知需分别核实。
enum class MaintenanceError { InvalidArgument,
                              Busy,
                              UnsupportedFormat,
                              UnsafePath,
                              AlreadyExists,
                              InvalidPlan,
                              StalePlan,
                              IntegrityError,
                              CheckIncomplete,
                              QuarantinePresent,
                              MaintenancePending,
                              StorageFull,
                              IoError,
                              CommitOutcomeUnknown,
                              PublicationOutcomeUnknown,
                              Cancelled,
                              InternalError,
                              UserLimitBelowOccupancy };

/// 描述失败时操作是否已经产生可确认的效果。
enum class MaintenanceOutcome { NotStarted,
                                Confirmed,
                                Unknown };

/// code 说明为什么失败，outcome 说明副作用能否确认。Unknown 时须先核对数据库或发布目录，不能盲目重试。
struct MaintenanceFailure {
    MaintenanceError code;
    MaintenanceStage stage;
    OperationId operationId;
    MaintenanceOutcome outcome;
    MaintenanceReportStatus reportStatus = MaintenanceReportStatus::Incomplete;
    std::optional<std::filesystem::path> artifact;  // 只向本地操作者返回，不进HTTP或集中日志。
    std::optional<MaintenanceActionId> action;
};

/// 携带维护结果或失败现场，调用方须先判断所在分支。
template <class T>
class [[nodiscard]] MaintenanceResult {
public:
    MaintenanceResult(T value) : value_(std::move(value)) {}
    MaintenanceResult(MaintenanceFailure failure) : value_(std::move(failure)) {}
    explicit operator bool() const noexcept { return std::holds_alternative<T>(value_); }

    /// 借用成功值以便原地修改，调用前须检查操作成功。
    T& value() & { return std::get<T>(value_); }

    /// 只读借用成功值，引用有效期不超过结果对象。
    const T& value() const& { return std::get<T>(value_); }

    /// 从成功分支取出可移动的值，临时结果销毁前须完成移交。
    T&& value() && { return std::get<T>(std::move(value_)); }

    /// 读取失败阶段和已知副作用，结果未知时先核实现场。
    const MaintenanceFailure& error() const { return std::get<MaintenanceFailure>(value_); }

private:
    std::variant<T, MaintenanceFailure> value_;
};

/// 携带维护结果或失败现场，调用方须先判断所在分支。
template <>
class [[nodiscard]] MaintenanceResult<void> {
public:
    MaintenanceResult() = default;
    MaintenanceResult(MaintenanceFailure failure) : failure_(std::move(failure)) {}
    explicit operator bool() const noexcept { return !failure_; }

    /// 读取失败阶段和已知副作用，结果未知时先核实现场。
    const MaintenanceFailure& error() const { return failure_.value(); }

private:
    std::optional<MaintenanceFailure> failure_;
};
}  // namespace anof
