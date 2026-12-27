// 按额度作用域读取用量、创建账本、调整限制并计入直接使用量。

#pragma once

#include <anof/core/Result.h>
#include <anof/domain/drive/Quota.h>

namespace anof {
/// 按空间或贡献者读取逻辑额度快照。
class QuotaReader {
public:
    virtual ~QuotaReader() = default;

    /// 读取指定计费范围的用量、预留和版本。
    virtual Result<QuotaSnapshot> get(const QuotaScope&) = 0;
};

/// 更新指定范围的额度账，涉及多个范围时须在同一事务内完成。
class QuotaRepository : public QuotaReader {
public:
    /// 为新空间或贡献者建立初始额度账。
    virtual Result<void> insert(const QuotaScope&, const QuotaSnapshot&) = 0;

    /// 下调不得低于 used+reserved；条件不符 PreconditionFailed，实际变更递增 revision。
    virtual Result<QuotaSnapshot> setLimit(const QuotaScope&, Revision expected, QuotaDelta) = 0;

    /// 将指定增量计入已用额度。
    /// 所有额度写入共享所属事务；缺失额度行 IntegrityError，算术/版本溢出整体失败。
    virtual Result<void> chargeUsed(const QuotaScope&, QuotaDelta) = 0;
};
}  // namespace anof
