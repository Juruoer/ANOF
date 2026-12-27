// 将上传记录与当前可解析的目标路径组合成展示数据。

#pragma once
#include <anof/domain/drive/SpacePath.h>
#include <anof/domain/transfer/Upload.h>

#include <variant>

namespace anof {
/// 表示目标路径当前无法解析，不能用空路径代替。
struct TargetPathUnavailable {};

/// 向调用方明确区分可展示路径与不可用的情况。
using UploadTargetPath = std::variant<SpacePath, TargetPathUnavailable>;

/// 必须由授权快照产生；没有缺省成功、猜造原目标或缺字段即unavailable的回退。
struct UploadPresentation {
    UploadTarget originalTarget;
    std::optional<UtcTime> historyHiddenAt;
    UploadTargetPath targetPath;
};
}  // namespace anof
