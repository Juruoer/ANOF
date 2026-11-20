#pragma once
#include <anof/domain/drive/DirectoryPolicy.h>

namespace anof {
// 空间内相对路径；不包含空间根名。空分段列表表示根，其余分段沿用Node名称规则。
class SpacePath {
public:
    static Result<SpacePath> parse(std::vector<std::string> segments);
    const std::vector<std::string>& segments() const noexcept { return segments_; }
    std::string display() const;
private:
    explicit SpacePath(std::vector<std::string> segments) : segments_(std::move(segments)) {}
    std::vector<std::string> segments_;
};
inline constexpr std::size_t kSpacePathBytes = kMaxDirectoryDepth * 256;
}  // namespace anof
