// 在实例设置的同一版本下读取人数限制和替换注册默认额度。

#pragma once

#include <anof/domain/instance/QuotaDefaults.h>

#include <optional>

namespace anof {
/// 在当前读快照中读取实例级策略。
class SettingsReader {
public:
    virtual ~SettingsReader() = default;

    /// 读取实例当前设置，供授权及条件更新使用。
    virtual Result<std::optional<InstanceSettings>> get() = 0;
};

/// 在引导或管理员操作所在事务中维护实例设置。
class SettingsRepository : public SettingsReader {
public:
    /// 仅在实例引导事务中写入初始设置。
    virtual Result<void> insertBootstrap(const InstanceSettings&) = 0;

    /// 仅更新两组默认额度和共享版本。缺行或损坏为 IntegrityError，条件不符为 PreconditionFailed。
    /// 同值不写。返回事务内的结果，调用方在 changed 时追加身份审计并负责提交。
    virtual Result<QuotaDefaultsChange> replaceQuotaDefaults(QuotaDefaultsTag expected, const QuotaDefaults&) = 0;
};
}  // namespace anof
