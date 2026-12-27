#include <anof/domain/drive/SpacePath.h>

namespace anof {
Result<SpacePath> SpacePath::parse(std::vector<std::string> segments) {
    if (segments.size() > kMaxDirectoryDepth) return ErrorCode::DepthLimitExceeded;
    for (const auto& segment : segments) {
        auto valid = validateDirectoryName(segment);
        if (!valid) return valid.error();
    }
    return SpacePath(std::move(segments));
}
std::string SpacePath::display() const {
    std::string text;
    for (const auto& segment : segments_) {
        text += '/';
        text += segment;
    }
    return text.empty() ? "/" : text;
}
}  // namespace anof
