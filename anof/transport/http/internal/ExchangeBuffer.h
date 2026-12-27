// 为含凭据的请求和响应提供可清零的固定容量缓冲。

#pragma once

#include <algorithm>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>

namespace anof::http::internal {
/// 为单次交换暂存可能包含凭据的字节，固定容量避免扩容遗留副本。
/// append 从末端追加，take 复制并擦除前缀，取出后须调用 clear 才能复用整段容量。
/// 销毁时擦除缓冲内剩余的内容，调用方负责清理取出的副本。
class ExchangeBuffer {
public:
    explicit ExchangeBuffer(std::size_t capacity) : bytes_(capacity ? new char[capacity] : nullptr), capacity_(capacity) {}
    ~ExchangeBuffer() { clear(); }
    ExchangeBuffer(const ExchangeBuffer&) = delete;
    ExchangeBuffer& operator=(const ExchangeBuffer&) = delete;
    /// 将输入追加到缓冲末端。输入不能与写入区重叠，容量不足时返回 false 且保持原内容。
    bool append(std::string_view text) {
        if (text.size() > capacity_ - size_) return false;
        if (!text.empty()) std::memcpy(bytes_.get() + size_, text.data(), text.size());
        size_ += text.size();
        return true;
    }
    /// 借用尚未取出的字节，修改或销毁缓冲后须重新获取。
    std::string_view view() const noexcept {
        return size_ == offset_ ? std::string_view{} : std::string_view(bytes_.get() + offset_, size_ - offset_);
    }
    /// 复制至多 maximum 个字节并擦除对应前缀，调用方负责返回的副本，最大长度须非零。
    std::string take(std::size_t maximum) {
        if (maximum == 0) throw std::invalid_argument("Zero response chunk limit");
        const auto count = std::min(view().size(), maximum);
        std::string chunk(view().substr(0, count));
        erase(offset_, count);
        offset_ += count;
        return chunk;
    }
    /// 擦除剩余内容并重置读写位置。
    void clear() noexcept {
        erase(offset_, size_ - offset_);
        offset_ = size_ = 0;
    }

private:
    /// 覆盖指定的有效区间，调用方先检查边界。
    void erase(std::size_t start, std::size_t count) noexcept {
        volatile char* data = bytes_.get();
        for (std::size_t i = start; i < start + count; ++i) data[i] = 0;
    }
    std::unique_ptr<char[]> bytes_;
    std::size_t capacity_;
    std::size_t size_ = 0;
    std::size_t offset_ = 0;
};
}  // namespace anof::http::internal
