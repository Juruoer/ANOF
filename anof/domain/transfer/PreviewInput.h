// 预览识别器只借用按原文偏移定位的块。生产读取与加密认证由所属磁盘线程完成。
#pragma once

#include <anof/domain/transfer/Preview.h>
#include <anof/domain/transfer/TransferValues.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <variant>

namespace anof {
/// 一次请求的结构和读取预算。包括首块，跨轨道、标签、嵌套结构共用。
struct PreviewLimits {
    static constexpr std::size_t blocks = 16;
    static constexpr std::size_t structures = 1024;
    static constexpr std::size_t depth = 8;
    static constexpr std::size_t tracks = 64;
    static constexpr std::chrono::milliseconds elapsed{ 500 };
};

/// 只接受从块边界开始的完整块或文件尾块，先检查范围再求差。
class PreviewRead {
public:
    /// 定位覆盖指定原文字节的块。空文件和 EOF 没有可读块。
    static Result<PreviewRead> covering(FileLength size, std::uint64_t position) {
        const auto length = static_cast<std::uint64_t>(size.value());
        if (position >= length) return ErrorCode::InvalidArgument;
        const auto start = position - position % kPreviewProbeBytes;
        const auto count = std::min<std::uint64_t>(length - start, kPreviewProbeBytes);
        return PreviewRead(UploadOffset::from(static_cast<std::int64_t>(start)).value(), static_cast<std::size_t>(count));
    }
    UploadOffset offset() const noexcept { return offset_; }
    std::size_t count() const noexcept { return count_; }

private:
    PreviewRead(UploadOffset offset, std::size_t count) : offset_(offset), count_(count) {}
    UploadOffset offset_;
    std::size_t count_;
};

/// 供同步解析器定位读取。返回的原文只借用至下一次读取或输入销毁，不能跨线程保存。
class PreviewInput {
public:
    virtual ~PreviewInput() = default;
    virtual FileLength size() const noexcept = 0;
    /// 仅返回已认证的原文。存储故障原样上报，不可作为格式不支持。
    virtual Result<std::string_view> read(PreviewRead) = 0;
    /// 提供单调时间，以便在每次定位和结构解析之间检查预算。
    virtual std::chrono::steady_clock::time_point now() const noexcept = 0;
};

/// 读取成功时返回借用块。越界或预算不足返回不支持，读取错误使用 Result 的失败分支。
using PreviewSample = std::variant<std::string_view, PreviewUnsupported>;

/// 同一次探测共用一个计数器。命中上层缓存时无需重新计入读盘次数。
class PreviewBudget {
public:
    explicit PreviewBudget(PreviewInput& input) : input_(input), started_(input.now()) {}
    PreviewBudget(const PreviewBudget&) = delete;
    PreviewBudget& operator=(const PreviewBudget&) = delete;

    /// 从根结构第 1 层起计数，轨道同时占用一个结构名额。
    bool enter(std::size_t depth, bool track = false) {
        if (!depth || depth > PreviewLimits::depth || structures_ >= PreviewLimits::structures ||
            (track && tracks_ >= PreviewLimits::tracks) || expired()) return false;
        ++structures_;
        if (track) ++tracks_;
        return true;
    }

    /// 调用前后都检查耗时。已发生的读失败优先，短读不能被解释为样本截断。
    Result<PreviewSample> sample(std::uint64_t position) {
        auto part = PreviewRead::covering(input_.size(), position);
        if (!part || blocks_ >= PreviewLimits::blocks || expired()) return PreviewSample{ PreviewUnsupported{} };
        ++blocks_;
        auto bytes = input_.read(part.value());
        if (!bytes) return bytes.error();
        if (bytes.value().size() != part.value().count()) return ErrorCode::IntegrityError;
        if (expired()) return PreviewSample{ PreviewUnsupported{} };
        return PreviewSample{ bytes.value() };
    }
    bool expired() const noexcept { return input_.now() - started_ >= PreviewLimits::elapsed; }

private:
    PreviewInput& input_;
    std::chrono::steady_clock::time_point started_;
    std::size_t blocks_ = 0, structures_ = 0, tracks_ = 0;
};
}  // namespace anof
