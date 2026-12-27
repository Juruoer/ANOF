// 表示空间内的逻辑路径，供展示及回收站原路径恢复使用。

#pragma once
#include <anof/domain/drive/DirectoryPolicy.h>

namespace anof {
/// 空间内相对路径；不包含空间根名。空分段列表表示根，其余分段沿用Node名称规则。
class SpacePath {
public:
    /// 校验每个分段以及整体深度，空序列表示空间根。
    static Result<SpacePath> parse(std::vector<std::string> segments);
    const std::vector<std::string>& segments() const noexcept { return segments_; }

    /// 生成用户可读的逻辑路径，不能把结果用于访问宿主文件系统。
    std::string display() const;

private:
    explicit SpacePath(std::vector<std::string> segments) : segments_(std::move(segments)) {}
    std::vector<std::string> segments_;
};
inline constexpr std::size_t kSpacePathBytes = kMaxDirectoryDepth * 256;
}  // namespace anof
