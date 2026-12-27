// 将成功值或错误按值交给调用者，支持无返回值和只能移动的结果。

#pragma once

#include <anof/core/Error.h>

#include <utility>
#include <variant>

namespace anof {

/// 先判断成功与否再取对应分支，取错分支会抛出 std::bad_variant_access。
/// 访问器返回对象内部的引用，若结果是临时对象，须在它销毁前取走所需的值。
template <typename T>
class [[nodiscard]] Result {
public:
    Result(T value) : state_(std::move(value)) {}
    Result(Error error) : state_(error) {}
    Result(ErrorCode code) : state_(Error{ code }) {}

    bool hasValue() const noexcept { return std::holds_alternative<T>(state_); }
    explicit operator bool() const noexcept { return hasValue(); }

    /// 借用成功值以便原地修改，调用前须检查操作成功。
    T& value() & { return std::get<T>(state_); }

    /// 只读借用成功值，引用有效期不超过结果对象。
    const T& value() const& { return std::get<T>(state_); }

    /// 从成功分支取出可移动的值，临时结果销毁前须完成移交。
    T&& value() && { return std::get<T>(std::move(state_)); }

    /// 仅失败时读取错误，成功分支调用会抛出异常。
    const Error& error() const { return std::get<Error>(state_); }

private:
    std::variant<T, Error> state_;
};

/// 表示无返回值操作，默认构造即成功。
template <>
class [[nodiscard]] Result<void> {
public:
    Result() = default;
    Result(Error error) : error_(error), success_(false) {}
    Result(ErrorCode code) : Result(Error{ code }) {}

    bool hasValue() const noexcept { return success_; }
    explicit operator bool() const noexcept { return hasValue(); }

    /// 检查无返回值操作是否成功，失败时抛出 std::bad_variant_access。
    void value() const {
        if (!success_) throw std::bad_variant_access{};
    }

    /// 仅失败时读取错误，成功分支调用会抛出异常。
    const Error& error() const {
        if (success_) throw std::bad_variant_access{};
        return error_;
    }

private:
    // void 成功分支无需联合存储；始终初始化所有字段，避免优化复制时的未初始化诊断。
    Error error_{ ErrorCode::InternalError };
    bool success_ = true;
};

}  // namespace anof
