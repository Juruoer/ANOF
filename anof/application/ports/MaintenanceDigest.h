// 为维护证据与计划的确定性编码计算摘要。

#pragma once
#include <anof/domain/transfer/TransferValues.h>
namespace anof {
/// 为维护计划和证据生成可重复比较的摘要。
class MaintenanceDigest {
public:
    virtual ~MaintenanceDigest() = default;

    /// 对给定字节计算摘要，调用方负责先生成确定的编码。
    virtual Result<Sha256> digest(std::string_view) = 0;
};
}  // namespace anof
