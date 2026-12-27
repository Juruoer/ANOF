// 定义初始化输入、引导数据及能区分失败阶段的返回值。

#pragma once
#include <anof/application/ports/InstancePreparation.h>
#include <anof/domain/drive/NodeAccounting.h>
#include <anof/domain/identity/User.h>
#include <anof/domain/instance/InstanceFormat.h>
#include <anof/domain/instance/InstanceSettings.h>

#include <variant>

namespace anof {
/// 区分初始化失败的原因，供调用者选择处置方式。
enum class InitError {
    InvalidInput,
    NotFound,
    AlreadyExists,
    Busy,
    IncompleteInitialization,
    UnsupportedFormat,
    IntegrityError,
    StorageFull,
    CommitOutcomeUnknown,
    PublicationOutcomeUnknown,
    IoError,
    InternalError
};

/// 标记初始化推进到的阶段，便于判断磁盘上可能已有的产物。
enum class InitStage {
    Validate,
    HashPassword,
    CreateDirectory,
    AcquireLock,
    WritePending,
    WriteConfiguration,
    CreateDatabase,
    Bootstrap,
    Verify,
    PublishFormat,
    ClearPending
};

/// 保留失败原因和阶段，即使初始化未返回回执也能定位中断位置。
struct InitFailure {
    InitError code;
    InitStage stage;
};

/// 不复用业务错误枚举：数据库提交未知和文件发布未知是不同恢复事实。
template <typename T>
class [[nodiscard]] InitResult {
public:
    InitResult(T value) : state_(std::move(value)) {}
    InitResult(InitFailure error) : state_(error) {}
    bool hasValue() const noexcept { return std::holds_alternative<T>(state_); }
    explicit operator bool() const noexcept { return hasValue(); }

    /// 借用成功值以便原地修改，调用前须检查操作成功。
    T& value() & { return std::get<T>(state_); }

    /// 只读借用成功值，引用有效期不超过结果对象。
    const T& value() const& { return std::get<T>(state_); }

    /// 从成功分支取出可移动的值，临时结果销毁前须完成移交。
    T&& value() && { return std::get<T>(std::move(state_)); }

    /// 仅在失败时读取初始化阶段和原因。
    const InitFailure& error() const { return std::get<InitFailure>(state_); }

private:
    std::variant<T, InitFailure> state_;
};

/// 无返回值的初始化步骤，成功时不携带回执。
template <>
class [[nodiscard]] InitResult<void> {
public:
    InitResult() = default;
    InitResult(InitFailure error) : state_(error) {}
    bool hasValue() const noexcept { return std::holds_alternative<std::monostate>(state_); }
    explicit operator bool() const noexcept { return hasValue(); }

    /// 检查无返回值操作是否成功，失败时抛出 std::bad_variant_access。
    void value() const { (void)std::get<std::monostate>(state_); }

    /// 仅在失败时读取初始化阶段和原因。
    const InitFailure& error() const { return std::get<InitFailure>(state_); }

private:
    std::variant<std::monostate, InitFailure> state_;
};

/// 将实例标识、内容绑定及格式约定用于核对文件系统与数据库。
struct InitializationIdentity {
    InstanceId instanceId;
    OperationId operationId;
    ContentBinding content{};
    static constexpr std::int64_t schemaVersion = kInstanceSchemaVersion;
    static constexpr std::int64_t formatVersion = kInstanceFormatVersion;
};

/// 成功引导后返回实例、管理员和两个初始空间的标识。
struct InitReceipt {
    InitializationIdentity identity;
    UserId adminUserId;
    SpaceId publicSpaceId;
    SpaceId privateSpaceId;
};

/// 分别指定初始私有空间、公共空间及个人贡献的额度。
struct InitialQuotas {
    QuotaDelta privateSpace;
    QuotaDelta publicSpace;
    QuotaDelta contribution;
};

/// 汇总首次创建使用的绝对路径、管理员资料、额度与实例配置。
struct InitOptions {
    std::filesystem::path absoluteRoot;
    LoginName adminLogin;
    DisplayName adminDisplayName;
    InitialQuotas quotas;
    UserLimit maxUsers;
    InstanceConfiguration configuration;
};

/// 一次性写入初始账户、空间和根节点所需的关联数据，仅含编码后的密码。
struct BootstrapSeed {
    InitializationIdentity identity;
    UserId adminUserId;
    LoginName adminLogin;
    DisplayName adminDisplayName;
    EncodedPasswordHash encodedPassword;
    SpaceId publicSpaceId;
    SpaceId privateSpaceId;
    NodeId publicRootId;
    NodeId privateRootId;
    InitialQuotas quotas;
    UserLimit maxUsers;
    RequestId requestId;
    UtcTime createdAt;
};

/// 检查初始额度是否能容纳所需资源。
Result<void> validateInitialQuotas(const InitialQuotas& quotas);

/// 根据初始根节点计算实例节点总账的起点。
Result<NodeAccounting> initialNodeAccounting(const BootstrapSeed&);

/// 写库前核对种子各部分的关联关系和额度约束。
Result<void> validateBootstrapSeed(const BootstrapSeed& seed);
}  // namespace anof
