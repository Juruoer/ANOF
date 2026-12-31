#include <anof/domain/transfer/PreviewProbe.h>

#include <cstdint>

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

bool jpeg(Bytes b) {
    b.remove_prefix(2);
    while (b.size() >= 4 && byte(b, 0) == 0xff) {
        do {
            b.remove_prefix(1);
        } while (!b.empty() && byte(b, 0) == 0xff);
        if (b.size() < 3) return false;
        unsigned marker = byte(b, 0), len = be16(b, 1);
        if (len < 2 || len >= b.size()) return false;
        if (marker >= 0xc0 && marker <= 0xc2) {
            if (len < 11 || !be16(b, 4) || !be16(b, 6)) return false;
            auto channels = byte(b, 8);
            return byte(b, 3) == 8 && channels && len == 8 + 3 * channels;
        }
        if (marker != 0xc4 && marker != 0xdb && marker != 0xdd && marker != 0xfe &&
            (marker < 0xe0 || marker > 0xef)) return false;
        b.remove_prefix(len + 1);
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
bool wave(Bytes b) {
    auto remaining = le32(b, 4) - 4;
    b.remove_prefix(12);
    while (b.size() >= 8) {
        std::uint64_t n = le32(b, 4), step = 8 + n + (n & 1);
        if (step > remaining || step > b.size()) return false;
        if (starts(b, "fmt ")) {
            if (n < 16) return false;
            unsigned fmt = le16(b, 8), channels = le16(b, 10), hz = le32(b, 12), align = le16(b, 20), bits = le16(b, 22);
            return (fmt == 1 || fmt == 3) && channels && hz && align && bits &&
                   (fmt == 1 || bits == 32 || bits == 64) && channels * ((bits + 7) / 8) == align &&
                   static_cast<std::uint64_t>(hz) * align == le32(b, 16);
        }
        remaining -= static_cast<unsigned>(step);
        b.remove_prefix(step);
    }
    return false;
}

bool mp3(Bytes b, std::uint64_t size) {
    if (starts(b, "ID3")) {
        if (b.size() < 10 || byte(b, 3) < 2 || byte(b, 3) > 4 || byte(b, 4) == 255 ||
            (byte(b, 5) & (0xffU >> (byte(b, 3))))) return false;
        unsigned length = 0;
        for (unsigned i = 6; i < 10; ++i) {
            if (byte(b, i) > 127) return false;
            length = length * 128 + byte(b, i);
        }
        length += 10 + ((byte(b, 5) & 16) ? 10 : 0);
        if (length > b.size()) return false;
        b.remove_prefix(length);
        size -= length;
    }
    if (b.size() < 4 || byte(b, 0) != 255 || (byte(b, 1) & 0xe6) != 0xe2 || (byte(b, 3) & 3) == 2) return false;
    unsigned ver = (byte(b, 1) >> 3) & 3, index = byte(b, 2) >> 4, rate = (byte(b, 2) >> 2) & 3;
    if (ver == 1 || rate == 3 || !index || index == 15) return false;
    constexpr unsigned v1[] = { 0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320 };
    constexpr unsigned v2[] = { 0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160 };
    constexpr unsigned hz[] = { 44100, 48000, 32000 };
    constexpr unsigned shifts[] = { 2, 0, 1, 0 };
    unsigned freq = hz[rate] >> shifts[ver];
    unsigned frame = (ver == 3 ? 144000 * v1[index] : 72000 * v2[index]) / freq + ((byte(b, 2) >> 1) & 1);
    return frame <= size && frame <= b.size();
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

bool box(Element& parent, Bytes& name, Element& body) {
    auto b = parent.data;
    if (b.size() < 8) return false;
    std::uint64_t n = be32(b, 0);
    unsigned header = 8;
    name = b.substr(4, 4);
    if (n == 1) {
        if (b.size() < 16) return false;
        header = 16;
        n = (std::uint64_t(be32(b, 8)) << 32) | be32(b, 12);
    } else if (!n)
        n = parent.length;
    Element skip{};
    return n >= header && parent.take(header, skip) && parent.take(n - header, body);
}

// 每条轨道只认直属 mdia 下的一个媒体处理器，不在数据块里搜索字符串。
bool child(Element parent, Bytes wanted, Element& found) {
    bool seen = false;
    while (parent.length) {
        Bytes name;
        Element payload{};
        if (!box(parent, name, payload)) return false;
        if (name == wanted) {
            if (seen) return false;
            seen = true;
            found = payload;
        }
    }
    return seen;
}

ContentPresentation mp4(Element file) {
    Bytes name;
    Element payload{};
    if (!box(file, name, payload) || name != "ftyp" || !payload.complete() || payload.length < 8 || payload.length % 4)
        return PreviewUnsupported{};
    bool m4a = false, videoBrand = false;
    for (std::size_t i = 0; i < payload.length; i += 4) {
        if (i == 4) continue;
        auto brand = payload.data.substr(i, 4);
        if (brand == "M4V " || brand == "avc1") videoBrand = true;
        if (brand == "M4A ")
            m4a = true;
        else if (brand != "isom" && brand != "mp41" && brand != "mp42" && brand != "avc1" &&
                 brand != "M4V " && brand != "dash" &&
                 !(starts(brand, "iso") && brand[3] >= '2' && brand[3] <= '9'))
            return PreviewUnsupported{};
    }
    if (m4a && videoBrand) return PreviewUnsupported{};
    bool movie = false, audio = false, video = false, data = false;
    while (!file.data.empty()) {
        if (!box(file, name, payload)) return PreviewUnsupported{};
        if (name == "mdat" && payload.length) data = true;
        if (name != "moov") continue;
        if (movie || !payload.complete()) return PreviewUnsupported{};
        movie = true;
        while (payload.length) {
            Element track{}, media{}, handler{};
            if (!box(payload, name, track)) return PreviewUnsupported{};
            if (name != "trak") continue;
            if (!child(track, "mdia", media) || !child(media, "hdlr", handler) ||
                handler.length < 24 || be32(handler.data, 0)) return PreviewUnsupported{};
            auto kind = handler.data.substr(8, 4);
            if (kind == "vide")
                video = true;
            else if (kind == "soun")
                audio = true;
            else
                return PreviewUnsupported{};
        }
    }
    if (video) return accepted(!m4a, Type::Mp4Video);
    // 明确的音频品牌允许媒体数据在前。仅有 ftyp 或与视频品牌相矛盾时仍拒绝。
    return accepted(!videoBrand && (audio || (!movie && m4a && data)), Type::Mp4Audio);
}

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

bool webm(Element file) {
    std::uint64_t id;
    Element header{}, segment{}, item{};
    if (!element(file, id, header) || id != 0x1a45dfa3 || !header.complete()) return false;
    bool web = false;
    while (header.length) {
        if (!element(header, id, item)) return false;
        if (id == 0x4282) {
            if (web || item.data != "webm") return false;
            web = true;
        }
    }
    if (!web || !element(file, id, segment) || id != 0x18538067) return false;
    while (segment.length) {
        Element tracks{};
        if (!element(segment, id, tracks) || !tracks.complete()) return false;
        if (id != 0x1654ae6b) continue;
        bool video = false;
        while (tracks.length) {
            Element entry{};
            if (!element(tracks, id, entry)) return false;
            if (id != 0xae) continue;
            unsigned type = 0;
            while (entry.length) {
                if (!element(entry, id, item)) return false;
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
}  // namespace

ContentPresentation PreviewProbe::identify() const noexcept {
    auto b = prefix();
    auto size = static_cast<std::uint64_t>(fileSize().value());
    if (starts(b, "\xff\xd8")) return accepted(jpeg(b), Type::Jpeg);
    if (starts(b, "\x89PNG\r\n\x1a\n")) return accepted(png(b), Type::Png);
    if (starts(b, "GIF87a") || starts(b, "GIF89a")) return accepted(gif(b), Type::Gif);
    if (starts(b, "RIFF")) {
        if (b.size() < 12 || le32(b, 4) != size - 8) return PreviewUnsupported{};
        if (b.substr(8, 4) == "WEBP") return accepted(webp(b), Type::WebP);
        if (b.substr(8, 4) == "WAVE") return accepted(wave(b), Type::Wav);
        return PreviewUnsupported{};
    }
    if (starts(b, "ID3") || starts(b, "\xff")) return accepted(mp3(b, size), Type::Mp3);
    if (starts(b, "fLaC")) return accepted(flac(b), Type::Flac);
    if (starts(b, "OggS")) return accepted(ogg(b), Type::OggAudio);
    if (b.size() >= 8 && b.substr(4, 4) == "ftyp") return mp4({ b, size });
    if (starts(b, "\x1a\x45\xdf\xa3")) return accepted(webm({ b, size }), Type::WebMVideo);
    // 纯 ASCII 的文件头也可能属于禁用格式。主动文档至多作为源码返回。
    auto body = starts(b, "\xef\xbb\xbf") ? b.substr(3) : b;
    if (starts(body, "%PDF-") || starts(body, "Rar!") || starts(body, "PK\x03\x04") ||
        (b.size() >= 262 && b.substr(257, 5) == "ustar")) return PreviewUnsupported{};
    return accepted(text(b, size > b.size()), Type::PlainText);
}
}  // namespace anof
