// 为格式和读取预算测试构造媒体结构，偏移量与时间均可独立控制。
#pragma once
#include <anof/domain/transfer/PreviewInput.h>

#include <functional>
#include <string>
#include <vector>

namespace anof::testing {
/// 默认从小样本读取。用自定义回调和逻辑长度模拟稀疏对象，无需创建大文件。
struct PreviewInputFixture final : PreviewInput {
    std::string bytes;
    FileLength logicalSize;
    std::vector<PreviewRead> reads;
    std::chrono::steady_clock::time_point time{};
    std::chrono::milliseconds latency{};
    std::function<Result<std::string_view>(PreviewRead)> onRead;

    FileLength size() const noexcept override {
        return onRead ? logicalSize : FileLength::from(static_cast<std::int64_t>(bytes.size())).value();
    }
    std::chrono::steady_clock::time_point now() const noexcept override { return time; }
    Result<std::string_view> read(PreviewRead part) override {
        reads.push_back(part);
        time += latency;
        if (onRead) return onRead(part);
        return std::string_view(bytes).substr(static_cast<std::size_t>(part.offset().value()), part.count());
    }
};

/// 大端或小端写入四字节字段，供小型 ISO BMFF 与 RIFF 样本共用。
inline std::string previewLength(std::uint32_t size, bool little = false) {
    std::string data(4, 0);
    for (unsigned i = 0; i < 4; ++i) data[little ? i : 3 - i] = static_cast<char>(size >> (8 * i));
    return data;
}

/// 直接子结构由调用者拼装，便于插入大块或损坏长度。
inline std::string previewBox(std::string tag, const std::string& body) {
    return previewLength(static_cast<std::uint32_t>(body.size() + 8)) + tag + body;
}

/// 构造含音视频两轨的识别样本，按品牌切换 MP4 和 QuickTime。不是可播放的媒体。
inline std::string previewMovie(bool quickTime, std::size_t padding) {
    const auto track = [quickTime](std::string kind) {
        auto handler = std::string(4, 0) + (quickTime ? "mhlr" : std::string(4, 0)) + kind + std::string(12, 0);
        return previewBox("trak", previewBox("mdia", previewBox("hdlr", handler)));
    };
    auto movie = track("soun") + previewBox("free", std::string(padding, 0)) + track("vide");
    return previewBox("ftyp", std::string(quickTime ? "qt  " : "mp42") + std::string(4, 0)) +
           previewBox("mdat", std::string(kPreviewProbeBytes, 0)) + previewBox("moov", movie);
}

/// ID3v2.3 填充后接两个 128 kb/s 的完整 MPEG-1 Layer III 帧。
inline std::string previewMp3(std::uint32_t padding) {
    std::string tag("ID3\3\0\0", 6);
    for (int shift : { 21, 14, 7, 0 }) tag += static_cast<char>((padding >> shift) & 127);
    const auto frame = std::string("\xff\xfb\x90\0", 4) + std::string(413, 0);
    return tag + std::string(padding, 0) + frame + frame;
}

/// 让 JPEG 的合法 APP1 段跨过第一个读取块。
inline std::string previewJpeg() {
    return std::string("\xff\xd8\xff\xe1\x80\x02", 6) + std::string(32768, 0) +
           std::string("\xff\xc0\0\x0b\x08\0\x01\0\x01\x01\x01\x11\0", 13);
}

/// 用奇数长的 JUNK 块检查 WAV 对齐填充。
inline std::string previewWave() {
    auto body = "WAVEJUNK" + previewLength(32769, true) + std::string(32770, 0) + "fmt " + previewLength(16, true) +
                std::string("\1\0\2\0", 4) + previewLength(48000, true) + previewLength(192000, true) + std::string("\4\0\x10\0", 4);
    return "RIFF" + previewLength(static_cast<std::uint32_t>(body.size()), true) + body;
}

/// 允许传入未配对的代理码元，供编码拒绝测试使用。
inline std::string previewUtf16(std::u16string_view body, bool little) {
    std::string result = little ? "\xff\xfe" : "\xfe\xff";
    for (auto unit : body) {
        result += static_cast<char>(little ? unit : unit >> 8);
        result += static_cast<char>(little ? unit >> 8 : unit);
    }
    return result;
}
}  // namespace anof::testing
