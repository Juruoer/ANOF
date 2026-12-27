// 为平坦请求声明允许的字段、类型和缺省规则。

#pragma once

#include <anof/transport/http/JsonResponse.h>

#include <initializer_list>
#include <nlohmann/json.hpp>
#include <optional>
#include <string_view>
#include <vector>

namespace anof::http::internal {
/// 覆盖字符串当前内容并清空字符串。调用方或 JSON 解析器保存的其他副本不受影响。
void clearText(std::string& text) noexcept;
/// 区分文本、布尔和可否显式置空的整数。
enum class FieldType { Text,
                       Integer,
                       NullableInteger,
                       Boolean };
/// 描述字段并保存解析结果。
/// name 的存储须覆盖解析器寿命，seen 与 isNull 分别表示出现和显式置空。
struct Field {
    Field(std::string_view fieldName, FieldType fieldType = FieldType::Text, bool isRequired = true)
        : name(fieldName), type(fieldType), required(isRequired) {}
    std::string_view name;
    FieldType type = FieldType::Text;
    bool required = true;
    bool seen = false;
    bool isNull = false;
    std::string text;
    std::int64_t integer = 0;
    bool boolean = false;
};
/// 按预先声明的字段解析一份 JSON 对象，拒绝未知字段、重复键和嵌套容器。
/// parse 成功后按声明顺序读取字段，失败后也不可重用解析器。字段名须在解析器存活期间保持有效。
/// 析构时清理已保存的文本，调用方须提前复制需要保留的结果。
class FlatJson final : public nlohmann::json_sax<nlohmann::json> {
public:
    explicit FlatJson(std::initializer_list<Field> fields) : fields_(fields) {}
    /// 在正常和失败路径都覆盖已经保存的字符串字段。
    ~FlatJson() override;
    FlatJson(const FlatJson&) = delete;
    FlatJson& operator=(const FlatJson&) = delete;
    /// 按字节上限检查输入，成功后才可按声明顺序读取字段。
    std::optional<ProtocolError> parse(std::string_view body, std::size_t limit = kMaxJsonBytes);
    /// 返回解析器内部的字段引用，销毁后失效。
    const Field& operator[](std::size_t index) const { return fields_.at(index); }
    /// 仅可空整数接受显式 null，以便与省略字段和数值零区分。
    bool null() override;
    bool boolean(bool value) override;
    /// 接受非负整数，不将布尔值、负数或浮点数转换成计量。
    bool number_integer(number_integer_t value) override;
    /// 先检查有符号存储上限，再复用整数字段检查。
    bool number_unsigned(number_unsigned_t value) override;
    bool number_float(number_float_t, const string_t&) override { return false; }
    bool binary(binary_t&) override { return false; }
    bool start_array(std::size_t) override { return false; }
    bool end_array() override { return false; }
    /// 只允许最外层对象，进入第二个对象前立即停止。
    bool start_object(std::size_t) override;
    bool end_object() override;
    /// 在已解码的名字中匹配唯一字段，遇到重复键不覆盖旧值。
    bool key(string_t& value) override;
    /// 仅保存声明为文本的字段，处理后覆盖传入的临时字符串。
    bool string(string_t& value) override;
    bool parse_error(std::size_t, const std::string&, const nlohmann::detail::exception&) override { return false; }

private:
    std::vector<Field> fields_;
    Field* current_ = nullptr;
    bool started_ = false;
    bool ended_ = false;
};
}  // namespace anof::http::internal
