#pragma once

#include <anof/domain/instance/QuotaDefaults.h>

#include <optional>

namespace anof {
class SettingsReader {
public:
    virtual ~SettingsReader() = default;
    virtual Result<std::optional<InstanceSettings>> get() = 0;
};
class SettingsRepository : public SettingsReader {
public:
    virtual Result<void> insertBootstrap(const InstanceSettings&) = 0;
    // 仅更新两组默认额度和共享版本。缺行或损坏为 IntegrityError，条件不符为 PreconditionFailed。
    // 同值不写。返回事务内的结果，调用方在 changed 时追加身份审计并负责提交。
    virtual Result<QuotaDefaultsChange> replaceQuotaDefaults(QuotaDefaultsTag expected, const QuotaDefaults&) = 0;
};
}  // namespace anof
