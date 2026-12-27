// 为计数、字节和版本分别限定取值范围，防止跨单位运算与越界累加。

#pragma once

#include <anof/core/Result.h>

#include <cstdint>
#include <limits>

namespace anof {

/// 统一使用 SQLite 可表示的非负整数范围，但不暴露数据库类型。
template <typename Tag, std::int64_t Minimum = 0, std::int64_t Maximum = std::numeric_limits<std::int64_t>::max()>
class Quantity {
    static_assert(0 <= Minimum && Minimum <= Maximum);

public:
    /// 默认取下界，例如 Revision 从 1 开始，不能把默认构造当作缺失标记。
    Quantity() = default;

    /// 越界输入返回 InvalidArgument，不自动截断到上下界。
    static Result<Quantity> from(std::int64_t value) {
        if (value < Minimum || value > Maximum) return ErrorCode::InvalidArgument;
        return Quantity(value);
    }
    std::int64_t value() const noexcept { return value_; }

    /// 返回增加后的新值，负增量和越界都视为账目异常。
    Result<Quantity> add(std::int64_t delta) const {
        if (delta < 0 || value_ > Maximum - delta) {
            return ErrorCode::IntegrityError;
        }
        return Quantity(value_ + delta);
    }
    friend bool operator==(Quantity a, Quantity b) noexcept { return a.value_ == b.value_; }
    friend bool operator!=(Quantity a, Quantity b) noexcept { return !(a == b); }

private:
    explicit Quantity(std::int64_t value) : value_(value) {}
    std::int64_t value_ = Minimum;
};

/// 以字节计量容量，换算展示单位时再舍入。
using ByteCount = Quantity<struct ByteCountTag>;

/// 计量文件和目录占用的节点名额。
using NodeCount = Quantity<struct NodeCountTag>;

/// 条件更新使用的记录版本，从 1 开始。
using Revision = Quantity<struct RevisionTag, 1>;

/// 认证代次，用于识别签发后已经失效的身份。
using AuthEpoch = Quantity<struct AuthEpochTag>;

}  // namespace anof
