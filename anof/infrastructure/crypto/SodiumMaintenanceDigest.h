// 为离线维护提供不依赖文本编码的摘要适配器。

#pragma once
#include <anof/application/ports/MaintenanceDigest.h>
namespace anof::infrastructure::crypto {
/// 为离线维护计算二进制数据的摘要，按给定长度读取并返回自有结果。
class SodiumMaintenanceDigest final : public MaintenanceDigest {
public:
    /// 对整个输入计算 SHA-256，内嵌零字节也计入摘要。
    Result<Sha256> digest(std::string_view) override;
};
}  // namespace anof::infrastructure::crypto
