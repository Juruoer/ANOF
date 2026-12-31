#include <anof/domain/sharing/MaskedSharerName.h>

#include <algorithm>
#include <iterator>

namespace anof {
namespace {
struct Interval {
    char32_t first;
    char32_t last;
};

constexpr Interval hidden[] = {
#include "HiddenInitials.inc"
};
}  // namespace

MaskedSharerName::MaskedSharerName(const DisplayName& name) {
    // DisplayName 已验证 UTF-8，只取第一个完整码点。绝不跳过不可见字符去找下一个。
    const auto& text = name.value();
    if (text.empty()) return;
    const auto lead = static_cast<unsigned char>(text.front());
    const std::size_t length = lead < 0x80 ? 1 : lead < 0xe0 ? 2
                                             : lead < 0xf0   ? 3
                                                             : 4;
    char32_t point = length == 1 ? lead : lead & (0x7fu >> length);
    for (std::size_t i = 1; i < length; ++i)
        point = (point << 6) | (static_cast<unsigned char>(text[i]) & 0x3fu);

    const auto it = std::lower_bound(std::begin(hidden), std::end(hidden), point,
                                     [](Interval r, char32_t c) { return r.last < c; });
    if (it == std::end(hidden) || point < it->first) value_ = text.substr(0, length) + "***";
}
}  // namespace anof
