// 用类型标签区分不同实体的标识，集中处理 UUID 字节和规范文本的转换。

#pragma once

#include <anof/core/Result.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace anof {

/// 用 Tag 区分不同实体的 UUID，防止把一种标识误传给要求另一种标识的接口。
/// ID 只接受非 nil UUID 的规范分组形式；大小写输入统一输出为小写。
/// 不在这里生成随机数或假定外部 UUID 的版本。
template <typename Tag>
class Id {
public:
    /// 接受大小写十六进制 UUID，拒绝全零值和不规范的分隔符。
    static Result<Id> parse(std::string_view text) {
        if (text.size() != 36) return ErrorCode::InvalidArgument;
        std::array<std::uint8_t, 16> bytes{};
        std::size_t digit = 0;
        for (std::size_t i = 0; i < text.size(); ++i) {
            if (i == 8 || i == 13 || i == 18 || i == 23) {
                if (text[i] != '-') return ErrorCode::InvalidArgument;
                continue;
            }
            const char c = text[i];
            const int hex = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
                                                         : c >= 'A' && c <= 'F'   ? c - 'A' + 10
                                                                                  : -1;
            if (hex < 0) return ErrorCode::InvalidArgument;
            auto& byte = bytes[digit / 2];
            byte = static_cast<std::uint8_t>(byte * 16 + hex);
            ++digit;
        }
        if (std::all_of(bytes.begin(), bytes.end(), [](auto b) { return b == 0; })) {
            return ErrorCode::InvalidArgument;
        }
        return Id(bytes);
    }

    /// 借用标识的二进制表示，引用随当前对象失效。
    const std::array<std::uint8_t, 16>& bytes() const noexcept { return bytes_; }

    /// 生成带连字符的小写 UUID，便于跨接口比较。
    std::string toString() const {
        constexpr char hex[] = "0123456789abcdef";
        std::string text;
        text.reserve(36);
        for (std::size_t i = 0; i < bytes_.size(); ++i) {
            if (i == 4 || i == 6 || i == 8 || i == 10) text += '-';
            text += hex[bytes_[i] >> 4];
            text += hex[bytes_[i] & 15];
        }
        return text;
    }

    friend bool operator==(const Id& a, const Id& b) noexcept { return a.bytes_ == b.bytes_; }
    friend bool operator!=(const Id& a, const Id& b) noexcept { return !(a == b); }
    friend bool operator<(const Id& a, const Id& b) noexcept { return a.bytes_ < b.bytes_; }

private:
    explicit Id(std::array<std::uint8_t, 16> bytes) : bytes_(bytes) {}
    std::array<std::uint8_t, 16> bytes_;
};

/// 限定游标、配置和持久数据所属的实例。
using InstanceId = Id<struct InstanceIdTag>;

/// 标识一次业务操作，同一操作的重试可跨多个请求。
using OperationId = Id<struct OperationIdTag>;

/// 同一节点的每条独立分享都有自己的标识，标识本身不授予访问权。
using ShareId = Id<struct ShareIdTag>;

/// 登录列表中的独立标识，不能用来认证或推断令牌摘要。
using SessionId = Id<struct SessionIdTag>;

/// 标识邀请记录，不能用来兑换邀请码。
using InviteId = Id<struct InviteIdTag>;

/// 账户的稳定标识，登录名复用时仍区分新旧账户。
using UserId = Id<struct UserIdTag>;

/// 区分空间边界，同一空间中的节点共享此标识。
using SpaceId = Id<struct SpaceIdTag>;

/// 标识逻辑文件或目录，路径变化不改变其身份。
using NodeId = Id<struct NodeIdTag>;

/// 关联一次上传的进度、预留和清理工作。
using UploadId = Id<struct UploadIdTag>;

/// 标识一次移入回收站的记录，与原节点分开寻址。
using TrashId = Id<struct TrashIdTag>;

/// 标识可由多个文件节点共同引用的存储对象。
using BlobId = Id<struct BlobIdTag>;

/// 标识内容及其块版本，上传发布后仍用于校验。
using ContentId = Id<struct ContentIdTag>;

/// 当前 request ID 由可信入口生成 UUID；不接受 JSON 中指定的 actor 或 request ID。
using RequestId = Id<struct RequestIdTag>;

}  // namespace anof
