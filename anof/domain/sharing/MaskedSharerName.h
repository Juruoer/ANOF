// 分享来源仅保留显示名的首码点，避免原名越过访客接口。
#pragma once

#include <anof/domain/identity/IdentityValues.h>

namespace anof {
/// 最多 7 个 UTF-8 字节，不能用于识别账户。首字符不能独立展示时使用全星号。
class MaskedSharerName {
public:
    /// 全遮挡显示值。读取账户或授权失败时仍须返回错误。
    MaskedSharerName() = default;
    explicit MaskedSharerName(const DisplayName& name);
    const std::string& value() const noexcept { return value_; }

private:
    std::string value_ = "****";
};
}  // namespace anof
