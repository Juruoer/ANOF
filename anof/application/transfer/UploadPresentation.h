#pragma once
#include <anof/domain/drive/SpacePath.h>
#include <anof/domain/transfer/Upload.h>

#include <variant>

namespace anof {
struct TargetPathUnavailable {};
using UploadTargetPath = std::variant<SpacePath, TargetPathUnavailable>;
// 必须由授权快照产生；没有缺省成功、猜造原目标或缺字段即unavailable的回退。
struct UploadPresentation {
    UploadTarget originalTarget;
    std::optional<UtcTime> historyHiddenAt;
    UploadTargetPath targetPath;
};
}  // namespace anof
