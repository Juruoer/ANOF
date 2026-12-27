// 描述空间与成员贡献的逻辑额度，以及预留、转用量和释放操作。

#pragma once

#include <anof/core/Id.h>
#include <anof/core/Quantity.h>

#include <variant>

namespace anof {

/// 统计整个空间中的资源占用。
struct SpaceQuota {
    SpaceId spaceId;
    friend bool operator==(const SpaceQuota& a, const SpaceQuota& b) { return a.spaceId == b.spaceId; }
};

/// 按公共空间和贡献者分别记账。
struct PublicContributionQuota {
    SpaceId spaceId;
    UserId userId;
    friend bool operator==(const PublicContributionQuota& a, const PublicContributionQuota& b) {
        return a.spaceId == b.spaceId && a.userId == b.userId;
    }
};

/// 指定本次检查或更新针对哪一本逻辑额度账。
using QuotaScope = std::variant<SpaceQuota, PublicContributionQuota>;

/// 一次操作涉及的逻辑字节数和节点数，两项分别计算。
struct QuotaDelta {
    ByteCount bytes;
    NodeCount nodes;
};

/// 已用和预留共同占用上限，不能把预留再次分配。
struct QuotaState {
    QuotaDelta limit;
    QuotaDelta used;
    QuotaDelta reserved;
};

/// 将读到的额度与当时的版本绑定，供条件更新使用。
struct QuotaSnapshot {
    QuotaState state;
    Revision revision;
};

/// 纯计算不修改输入；数据库端口必须在事务内将检查与更新原子化。
Result<QuotaState> reserveQuota(const QuotaState&, QuotaDelta);

/// 把预留转为正式用量，返回新状态。
Result<QuotaState> commitQuotaReservation(const QuotaState&, QuotaDelta);

/// 撤销未兑现的预留，保留已用额度。
Result<QuotaState> releaseQuotaReservation(const QuotaState&, QuotaDelta);

/// 扣回已用额度，调用方负责确定实际释放量。
Result<QuotaState> releaseUsedQuota(const QuotaState&, QuotaDelta);

/// 直接增加已用额度，适用于没有先行预留的创建操作。
Result<QuotaState> chargeUsed(const QuotaState& state, QuotaDelta delta);

}  // namespace anof
