#include <anof/domain/transfer/PreviewProbe.h>

#include <array>
#include <cstdint>
#include <optional>
#include <string>

namespace anof {
namespace {
using Bytes = std::string_view;
using Type = PreviewType;

// 调用者先检查所在结构的最小长度。按字节读，避免未对齐访问和有符号字符扩展。
unsigned byte(Bytes b, std::size_t i) { return static_cast<unsigned char>(b[i]); }
unsigned le16(Bytes b, std::size_t i) { return byte(b, i) | (byte(b, i + 1) << 8); }
unsigned le32(Bytes b, std::size_t i) { return le16(b, i) | (le16(b, i + 2) << 16); }
unsigned be16(Bytes b, std::size_t i) { return (byte(b, i) << 8) | byte(b, i + 1); }
unsigned be32(Bytes b, std::size_t i) { return (be16(b, i) << 16) | be16(b, i + 2); }
bool starts(Bytes b, Bytes tag) { return b.substr(0, tag.size()) == tag; }

ContentPresentation accepted(bool ok, Type type) {
    if (ok) return type;
    return PreviewUnsupported{};
}

// 样本边界可以落在码点中间，但已有字节必须仍有合法补全方式。
bool text(Bytes b, bool more) {
    for (std::size_t i = 0; i < b.size();) {
        auto c = byte(b, i++);
        if (c < 128) {
            if ((c < 32 && c != 9 && c != 10 && c != 13) || c == 127) return false;
            continue;
        }
        if (c < 0xc2 || c > 0xf4) return false;
        unsigned count = 1U + (c >= 0xe0) + (c >= 0xf0);
        unsigned low = 0x80, high = 0xbf;
        if (c == 0xc2 || c == 0xe0) low = 0xa0;  // 排除 C1 及过长编码。
        if (c == 0xed) high = 0x9f;
        if (c == 0xf0) low = 0x90;
        if (c == 0xf4) high = 0x8f;
        for (unsigned j = 0; j < count; ++j) {
            if (i == b.size()) return more;
            auto x = byte(b, i++);
            if (x < low || x > high) return false;
            low = 0x80;
            high = 0xbf;
        }
    }
    return true;
}

/// 每次只借用一个原文块。小字段跨界时先保存左半部，再请求下一块。
/// read 失败与格式拒绝分开保存，避免把磁盘错误误报为不支持。
class Window {
public:
    explicit Window(PreviewInput& input) : size(static_cast<std::uint64_t>(input.size().value())), budget(input) {}
    const std::uint64_t size;
    PreviewBudget budget;
    std::optional<Error> failure;

    /// 返回包含目标位置的块中尚可使用的部分，视图只在下一次定位前有效。
    Bytes at(std::uint64_t pos) {
        if (pos >= size || failure) return {};
        if (pos < base_ || pos - base_ >= block_.size()) {
            block_ = {};
            auto result = budget.sample(pos);
            if (!result) {
                failure = result.error();
                return {};
            }
            auto bytes = std::get_if<Bytes>(&result.value());
            if (!bytes) return {};
            block_ = *bytes;
            base_ = pos - pos % kPreviewProbeBytes;
        }
        return block_.substr(pos - base_);
    }

    /// 只取有固定上限的头字段，不按不可信的容器长度分配空间。
    Bytes field(std::uint64_t pos, std::size_t n) {
        if (n > scratch_.size() || pos >= size || n > size - pos) return {};
        auto first = at(pos);
        if (first.empty()) return {};
        if (first.size() >= n) return first.substr(0, n);
        first.copy(scratch_.data(), first.size());
        auto rest = at(pos + first.size());
        if (rest.size() < n - first.size()) return {};
        rest.copy(scratch_.data() + first.size(), n - first.size());
        return { scratch_.data(), n };
    }

private:
    std::uint64_t base_ = 0;
    Bytes block_;
    std::array<char, 24> scratch_{};
};

/// 首块末尾若恰好只有高代理，须核对下一块的首个码元。
bool utf16(Window& w, Bytes b, bool little) {
    if (w.size % 2) return false;
    auto unit = [little](Bytes data, std::size_t i) { return little ? le16(data, i) : be16(data, i); };
    bool high = false;
    for (std::size_t i = 2; i < b.size(); i += 2) {
        auto c = unit(b, i);
        if ((c >= 0xdc00 && c <= 0xdfff) != high) return false;
        if ((c < 32 && c != 9 && c != 10 && c != 13) || (c >= 127 && c <= 159)) return false;
        high = c >= 0xd800 && c <= 0xdbff;
    }
    if (!high) return true;
    auto next = w.field(b.size(), 2);
    return !next.empty() && (unit(next, 0) >> 10) == 0x37;
}

/// 只在标记边界识别 SOF，APP 和表中的任意字节都不能充当尺寸。
bool jpeg(Window& w) {
    std::uint64_t pos = 2;
    while (pos < w.size) {
        if (!w.budget.enter(1)) return false;
        auto marker = w.field(pos++, 1);
        if (marker != "\xff") return false;
        do {
            marker = w.field(pos++, 1);
        } while (marker == "\xff");
        if (marker.empty()) return false;
        auto code = byte(marker, 0);
        auto length = w.field(pos, 2);
        if (length.empty()) return false;
        auto len = be16(length, 0);
        if (len < 2 || len > w.size - pos) return false;
        if (code >= 0xc0 && code <= 0xc2) {
            if (len < 11) return false;
            auto sof = w.field(pos + 2, 6);
            return !sof.empty() && byte(sof, 0) == 8 && be16(sof, 1) && be16(sof, 3) &&
                   byte(sof, 5) && len == 8 + 3 * byte(sof, 5);
        }
        if (code != 0xc4 && code != 0xdb && code != 0xdd && code != 0xfe &&
            (code < 0xe0 || code > 0xef)) return false;
        pos += len;
    }
    return false;
}

bool png(Bytes b) {
    if (b.size() < 33 || be32(b, 8) != 13 || b.substr(12, 4) != "IHDR") return false;
    for (auto i : { 16U, 20U })
        if (!be32(b, i) || be32(b, i) > 0x7fffffff) return false;
    if (byte(b, 26) || byte(b, 27) || byte(b, 28) > 1) return false;
    auto depth = byte(b, 24), color = byte(b, 25);
    if (color == 0 || color == 3)
        return depth == 1 || depth == 2 || depth == 4 || depth == 8 || (depth == 16 && color == 0);
    return (color == 2 || color == 4 || color == 6) && (depth == 8 || depth == 16);
}

bool gif(Bytes b) {
    if (b.size() < 13 || !le16(b, 6) || !le16(b, 8)) return false;
    auto flags = byte(b, 10);
    auto colors = 2U << (flags & 7);
    return !(flags & 128) || (b.size() >= 13 + 3 * colors && byte(b, 11) < colors);
}

bool webp(Bytes b) {
    if (b.size() < 20) return false;
    auto tag = b.substr(12, 4);
    std::uint64_t n = le32(b, 16);
    if (n + (n & 1) + 12 > le32(b, 4)) return false;
    if (tag == "VP8L") return n >= 5 && b.size() >= 25 && byte(b, 20) == 47 && !(byte(b, 24) & 0xe0);
    if (b.size() < 30 || n < 10) return false;
    if (tag == "VP8X") return n == 10 && !(le32(b, 20) & 0xffffffc1);
    return tag == "VP8 " && !(byte(b, 20) & 1) && (byte(b, 20) & 0x10) &&
           b.substr(23, 3) == "\x9d\x01\x2a" && (le16(b, 26) & 0x3fff) && (le16(b, 28) & 0x3fff);
}

// RIFF 的块长度不包括偶数字节对齐的填充。
bool wave(Window& w) {
    std::uint64_t pos = 12;
    while (pos < w.size) {
        if (!w.budget.enter(2)) return false;
        auto header = w.field(pos, 8);
        if (header.empty()) return false;
        std::uint64_t n = le32(header, 4), step = 8 + n + (n & 1);
        if (step > w.size - pos) return false;
        if (starts(header, "fmt ")) {
            if (n < 16) return false;
            auto b = w.field(pos + 8, 16);
            if (b.empty()) return false;
            unsigned fmt = le16(b, 0), channels = le16(b, 2), hz = le32(b, 4), align = le16(b, 12), bits = le16(b, 14);
            return (fmt == 1 || fmt == 3) && channels && hz && align && bits &&
                   (fmt == 1 || bits == 32 || bits == 64) && channels * ((bits + 7) / 8) == align &&
                   static_cast<std::uint64_t>(hz) * align == le32(b, 8);
        }
        pos += step;
    }
    return false;
}

/// 依据版本和采样率计算帧尾。允许变码率，下一帧的版本和采样率必须相同。
bool mp3(Window& w, Bytes prefix) {
    std::uint64_t pos = 0;
    if (starts(prefix, "ID3")) {
        if (!w.budget.enter(1) || prefix.size() < 10) return false;
        auto major = byte(prefix, 3), flags = byte(prefix, 5);
        if (major < 2 || major > 4 || byte(prefix, 4) == 255 || (flags & (255U >> major))) return false;
        for (unsigned i = 6; i < 10; ++i) {
            if (byte(prefix, i) > 127) return false;
            pos = pos * 128 + byte(prefix, i);
        }
        pos += 10;
        if (flags & 16) {
            std::array<char, 7> saved{};
            prefix.copy(saved.data(), saved.size(), 3);
            auto footer = w.field(pos, 10);
            if (!starts(footer, "3DI") || footer.substr(3) != Bytes(saved.data(), saved.size())) return false;
            pos += 10;
        }
    }
    unsigned previous = 0;
    for (unsigned i = 0; i < 2; ++i) {
        if (!w.budget.enter(1)) return false;
        auto b = w.field(pos, 4);
        if (b.empty() || byte(b, 0) != 255 || (byte(b, 1) & 0xe6) != 0xe2 || (byte(b, 3) & 3) == 2) return false;
        auto ver = (byte(b, 1) >> 3) & 3, index = byte(b, 2) >> 4, rate = (byte(b, 2) >> 2) & 3;
        if (ver == 1 || rate == 3 || !index || index == 15) return false;
        constexpr unsigned v1[] = { 0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320 };
        constexpr unsigned v2[] = { 0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160 };
        constexpr unsigned hz[] = { 44100, 48000, 32000 };
        constexpr unsigned shifts[] = { 2, 0, 1, 0 };
        // 三组采样率互不重叠，实际频率同时标识 MPEG 版本。
        unsigned freq = hz[rate] >> shifts[ver];
        unsigned frame = (ver == 3 ? 144000 * v1[index] : 72000 * v2[index]) / freq + ((byte(b, 2) >> 1) & 1);
        if ((i && previous != freq) || frame > w.size - pos) return false;
        previous = freq;
        pos += frame;
        if (pos == w.size) return true;
    }
    return true;
}

bool flac(Bytes b) {
    if (b.size() < 42 || (be32(b, 4) & 0x7fffffff) != 34 || be16(b, 8) < 16 || be16(b, 10) < be16(b, 8)) return false;
    auto hz = be32(b, 18) >> 12, bits = (be32(b, 18) >> 4) & 31;
    return hz && hz <= 655350 && bits >= 3;
}

bool ogg(Bytes b) {
    if (b.size() < 27 || byte(b, 4) || byte(b, 5) != 2 || le32(b, 18)) return false;
    auto count = byte(b, 26);
    if (b.size() < 27 + count) return false;
    unsigned first = 0, total = 0;
    bool ended = false;
    for (unsigned i = 0; i < count; ++i) {
        auto n = byte(b, 27 + i);
        total += n;
        if (!ended) {
            first += n;
            ended = n < 255;
        }
    }
    if (!ended || 27 + count + total > b.size()) return false;
    auto packet = b.substr(27 + count, first);
    if (starts(packet, "OpusHead") && first >= 19 && byte(packet, 8) == 1) {
        auto channels = byte(packet, 9);
        return channels && (byte(packet, 18) == 0 ? channels <= 2 && first == 19 : first == 21 + channels && byte(packet, 19) && byte(packet, 20) <= byte(packet, 19));
    }
    if (first != 30 || !starts(packet, "\x01vorbis") || le32(packet, 7) || !byte(packet, 11) || !le32(packet, 12)) return false;
    auto small = byte(packet, 28) & 15, large = byte(packet, 28) >> 4;
    return small >= 6 && small <= large && large <= 13 && byte(packet, 29) == 1;
}

// 容器可以延伸到样本之外。每次解析只借用当前父结构内可见的部分，声明长度另行保存。
struct Element {
    Bytes data;
    std::uint64_t length;
    bool complete() const { return length == data.size(); }
    bool take(std::uint64_t n, Element& out) {
        if (n > length) return false;
        out = { data.substr(0, n), n };
        data.remove_prefix(out.data.size());
        length -= n;
        return true;
    }
};

/// 保存绝对区间，不保留指向文件缓冲的视图。只在顶层接受延伸至 EOF 的零长度框。
struct Box {
    std::string tag;
    std::uint64_t start = 0, end = 0;
    bool next(Window& w, std::uint64_t& pos, std::uint64_t limit, unsigned depth) {
        if (limit - pos < 8) return false;
        auto b = w.field(pos, 8);
        if (b.empty()) return false;
        tag.assign(b.substr(4, 4));
        if (!w.budget.enter(depth, depth == 2 && tag == "trak")) return false;
        std::uint64_t n = be32(b, 0);
        start = pos + 8;
        if (n == 1) {
            if (limit - pos < 16) return false;
            auto extended = w.field(start, 8);
            if (extended.empty()) return false;
            n = (std::uint64_t(be32(extended, 0)) << 32) | be32(extended, 4);
            start += 8;
        } else if (!n && depth == 1)
            n = limit - pos;
        if (n < start - pos || n > limit - pos) return false;
        end = pos += n;
        return true;
    }
};

/// 遍历完整轨道集合，音轨在前时不能提前判为纯音频。
struct Movie {
    bool quick = false, audioBrand = false, videoBrand = false;
    bool audio = false, video = false;

    /// 未知兼容项不单独授予资格。图片品牌优先排除，QuickTime 只由主品牌决定。
    bool brands(Window& w, const Box& box) {
        if (box.end - box.start < 8 || (box.end - box.start) % 4) return false;
        bool known = false;
        for (auto i = box.start; i < box.end; i += 4) {
            if (i == box.start + 4) continue;
            auto b = w.field(i, 4);
            if (b.empty() || b == "avif" || b == "avis" || b == "heic" || b == "heix" || b == "hevc" || b == "hevx" ||
                b == "mif1" || b == "msf1" || b == "heif" || b == "jxl " || b == "jpeg") return false;
            if (i == box.start) quick = b == "qt  ";
            if (b == "M4A ") audioBrand = true;
            if (b == "M4V " || b == "avc1") videoBrand = true;
            if (b == "isom" || b == "mp41" || b == "mp42" || b == "dash" ||
                (starts(b, "iso") && b[3] >= '2' && b[3] <= '9')) known = true;
        }
        return !(audioBrand && (videoBrand || quick)) && (known || quick || audioBrand || videoBrand);
    }

    /// 只走 moov/trak/mdia/hdlr。逐层消费完兄弟节点，拒绝重复的媒体定义。
    bool tracks(Window& w, const Box& parent, unsigned depth) {
        bool found = false;
        for (auto pos = parent.start; pos < parent.end;) {
            Box box;
            if (!box.next(w, pos, parent.end, depth)) return false;
            if (depth == 2) {
                if (box.tag != "trak") continue;
                if (!tracks(w, box, 3)) return false;
            } else if (depth == 3) {
                if (box.tag != "mdia") continue;
                if (found || !tracks(w, box, 4)) return false;
            } else {
                if (box.tag != "hdlr") continue;
                if (found || box.end - box.start < 24) return false;
                auto h = w.field(box.start, 12);
                if (h.empty() || be32(h, 0) || (be32(h, 4) && !(quick && h.substr(4, 4) == "mhlr"))) return false;
                auto kind = h.substr(8, 4);
                if (kind == "vide")
                    video = true;
                else if (kind == "soun")
                    audio = true;
                else if (kind != "text" && kind != "subt" && kind != "sbtl" && kind != "meta" && kind != "tmcd")
                    return false;
            }
            found = true;
        }
        return found;
    }

    /// 直到 EOF 才能排除第二个 moov，或确认只有明确音频品牌和非空数据。
    ContentPresentation identify(Window& w) {
        std::uint64_t pos = 0;
        Box box;
        if (!box.next(w, pos, w.size, 1) || box.tag != "ftyp" || !brands(w, box)) return PreviewUnsupported{};
        bool movie = false, data = false;
        while (pos < w.size) {
            if (!box.next(w, pos, w.size, 1) || box.tag == "ftyp") return PreviewUnsupported{};
            if (box.tag == "mdat" && box.start < box.end) data = true;
            if (box.tag != "moov") continue;
            if (movie || !tracks(w, box, 2)) return PreviewUnsupported{};
            movie = true;
        }
        if (quick) return accepted(video, Type::QuickTimeVideo);
        if (video) return accepted(!audioBrand, Type::Mp4Video);
        return accepted(!videoBrand && (audio || (!movie && data && audioBrand)), Type::Mp4Audio);
    }
};

// EBML 的 ID 保留前导长度位，长度值去掉该位。未知长度只允许用于 Segment。
bool vint(Bytes& b, bool id, std::uint64_t& value, bool& unknown) {
    if (b.empty() || !byte(b, 0)) return false;
    unsigned marker = 128, n = 1;
    while (!(marker & byte(b, 0))) {
        marker >>= 1;
        ++n;
    }
    if (n > b.size() || (id && n > 4)) return false;
    value = byte(b, 0) & (id ? 255 : marker - 1);
    for (unsigned i = 1; i < n; ++i) value = (value << 8) | byte(b, i);
    unknown = value == ((std::uint64_t{ 1 } << (7 * n)) - 1);
    b.remove_prefix(n);
    return true;
}

bool element(Element& parent, std::uint64_t& id, Element& payload) {
    Bytes b = parent.data;
    std::uint64_t n;
    bool unknown;
    if (!vint(b, true, id, unknown) || !vint(b, false, n, unknown)) return false;
    Element skip{};
    if (!parent.take(parent.data.size() - b.size(), skip)) return false;
    if (unknown) {
        if (id != 0x18538067) return false;
        n = parent.length;
    }
    return parent.take(n, payload);
}

bool webm(Element file, PreviewBudget& budget) {
    std::uint64_t id;
    Element header{}, segment{}, item{};
    if (!budget.enter(1) || !element(file, id, header) || id != 0x1a45dfa3 || !header.complete()) return false;
    bool web = false;
    while (header.length) {
        if (!budget.enter(2) || !element(header, id, item)) return false;
        if (id == 0x4282) {
            if (web || item.data != "webm") return false;
            web = true;
        }
    }
    if (!web || !budget.enter(1) || !element(file, id, segment) || id != 0x18538067) return false;
    while (segment.length) {
        Element tracks{};
        if (!budget.enter(2) || !element(segment, id, tracks) || !tracks.complete()) return false;
        if (id != 0x1654ae6b) continue;
        bool video = false;
        while (tracks.length) {
            Element entry{};
            if (!element(tracks, id, entry) || !budget.enter(3, id == 0xae)) return false;
            if (id != 0xae) continue;
            unsigned type = 0;
            while (entry.length) {
                if (!budget.enter(4) || !element(entry, id, item)) return false;
                if (id == 0x83) {
                    if (type || item.length != 1 || !byte(item.data, 0)) return false;
                    type = byte(item.data, 0);
                }
            }
            if (!type) return false;
            if (type == 1) video = true;
        }
        return video;
    }
    return false;
}
/// 首块直接判型，只有已识别的候选格式可以请求后续块。
ContentPresentation classify(Window& w, Bytes b) {
    const auto size = w.size;
    if (starts(b, "\xff\xd8")) return accepted(jpeg(w), Type::Jpeg);
    if (starts(b, Bytes("\xff\xfe\0\0", 4)) || starts(b, Bytes("\0\0\xfe\xff", 4))) return PreviewUnsupported{};
    if (starts(b, "\xff\xfe") || starts(b, "\xfe\xff")) return accepted(utf16(w, b, byte(b, 0) == 255), Type::Utf16Text);
    if (starts(b, "\x89PNG\r\n\x1a\n")) return accepted(png(b), Type::Png);
    if (starts(b, "GIF87a") || starts(b, "GIF89a")) return accepted(gif(b), Type::Gif);
    if (starts(b, "RIFF")) {
        if (b.size() < 12 || le32(b, 4) != size - 8) return PreviewUnsupported{};
        if (b.substr(8, 4) == "WEBP") return accepted(webp(b), Type::WebP);
        if (b.substr(8, 4) == "WAVE") return accepted(w.budget.enter(1) && wave(w), Type::Wav);
        return PreviewUnsupported{};
    }
    if (starts(b, "ID3") || starts(b, "\xff")) return accepted(mp3(w, b), Type::Mp3);
    if (starts(b, "fLaC")) return accepted(flac(b), Type::Flac);
    if (starts(b, "OggS")) return accepted(ogg(b), Type::OggAudio);
    if (b.size() >= 8 && b.substr(4, 4) == "ftyp") return Movie{}.identify(w);
    if (starts(b, "\x1a\x45\xdf\xa3")) return accepted(webm({ b, size }, w.budget), Type::WebMVideo);
    // 纯 ASCII 的文件头也可能属于禁用格式。主动文档至多作为源码返回。
    auto body = starts(b, "\xef\xbb\xbf") ? b.substr(3) : b;
    if (starts(body, "%PDF-") || starts(body, "Rar!") || starts(body, "PK\x03\x04") ||
        (b.size() >= 262 && b.substr(257, 5) == "ustar")) return PreviewUnsupported{};
    return accepted(text(b, size > b.size()), Type::PlainText);
}
}  // namespace

Result<ContentPresentation> PreviewProbe::identify(PreviewInput& input) {
    Window window(input);
    auto b = window.at(0);
    auto result = window.size && b.empty() ? ContentPresentation{ PreviewUnsupported{} } : classify(window, b);
    if (window.failure) return *window.failure;
    if (window.budget.expired()) return ContentPresentation{ PreviewUnsupported{} };
    return result;
}
}  // namespace anof
