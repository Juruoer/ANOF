#pragma once

#include <anof/domain/instance/InstanceSettings.h>

namespace anof {
// 通用 QuotaDelta 可以表示零个节点，注册默认值则必须为两组额度各留至少一个节点。
class QuotaDefaults {
public:
    static Result<QuotaDefaults> from(QuotaDelta privateSpace, QuotaDelta contribution);
    QuotaDelta privateSpace() const noexcept { return privateSpace_; }
    QuotaDelta contribution() const noexcept { return contribution_; }
    friend bool operator==(const QuotaDefaults& a, const QuotaDefaults& b) noexcept {
        return a.privateSpace_.bytes == b.privateSpace_.bytes && a.privateSpace_.nodes == b.privateSpace_.nodes &&
               a.contribution_.bytes == b.contribution_.bytes && a.contribution_.nodes == b.contribution_.nodes;
    }

private:
    QuotaDefaults(QuotaDelta space, QuotaDelta contribution) : privateSpace_(space), contribution_(contribution) {}
    QuotaDelta privateSpace_;
    QuotaDelta contribution_;
};

struct QuotaDefaultsTag {
    InstanceId instance;
    Revision revision;
    friend bool operator==(const QuotaDefaultsTag& a, const QuotaDefaultsTag& b) noexcept {
        return a.instance == b.instance && a.revision == b.revision;
    }
};

struct QuotaDefaultsView {
    QuotaDefaultsTag tag;
    QuotaDefaults value;
};

struct QuotaDefaultsChange {
    QuotaDefaultsView current;
    bool changed;
};

Result<QuotaDefaultsView> quotaDefaultsView(const InstanceSettings&);
// 仅计算条件和新值。持久化仍须在同一写事务以实例和旧版本为条件，不能用计算结果覆盖整行。
Result<QuotaDefaultsChange> planQuotaDefaultsChange(const InstanceSettings&, QuotaDefaultsTag expected, const QuotaDefaults&);
}  // namespace anof
