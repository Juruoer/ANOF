// 校验交给预览识别器的原文前缀，区分对象短读和格式不支持。
#pragma once

#include <anof/domain/transfer/PreviewInput.h>
#include <anof/domain/transfer/TransferValues.h>

#include <string_view>

namespace anof {
/// 借用已完成读取和认证的原文字节。仅在缓冲区有效时同步识别，不跨线程或回调保存视图。
class PreviewProbe {
public:
    /// 始终从原文偏移零开始读取，空文件无需发起数据读取。
    static std::size_t required(FileLength size) noexcept {
        if (size.value() >= static_cast<std::int64_t>(kPreviewProbeBytes)) return kPreviewProbeBytes;
        return static_cast<std::size_t>(size.value());
    }

    /// 调用方负责拼齐前缀。短读不能交给文本识别，超长输入也不能扩大探测范围。
    static Result<PreviewProbe> from(FileLength size, std::string_view prefix) {
        if (prefix.size() < required(size)) return ErrorCode::IntegrityError;
        if (prefix.size() > required(size)) return ErrorCode::InvalidArgument;
        return PreviewProbe(size, prefix);
    }

    /// 在同一次探测预算内按需定位。格式不支持与预算耗尽返回 PreviewUnsupported，读取错误原样上报。
    static Result<ContentPresentation> identify(PreviewInput& input);

    FileLength fileSize() const noexcept { return size_; }
    std::string_view prefix() const noexcept { return prefix_; }

private:
    PreviewProbe(FileLength size, std::string_view prefix) : size_(size), prefix_(prefix) {}
    FileLength size_;
    std::string_view prefix_;
};
}  // namespace anof
