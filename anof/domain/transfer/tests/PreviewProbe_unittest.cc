// 用可逐字段改写的最小结构检查预览类型、歧义和截断。样本无需外部解码器。
#define BOOST_TEST_MODULE PreviewProbe
#include <anof/domain/transfer/PreviewProbe.h>

#include <boost/test/unit_test.hpp>
#include <string>
using namespace anof;
using namespace std::string_literals;

namespace {
ContentPresentation identify(const std::string& input) {
    auto size = FileLength::from(static_cast<std::int64_t>(input.size())).value();
    auto probe = PreviewProbe::from(size, std::string_view(input).substr(0, PreviewProbe::required(size)));
    return probe.value().identify();
}
void expect(const std::string& input, PreviewType type) {
    auto got = identify(input);
    BOOST_CHECK(std::holds_alternative<PreviewType>(got) && std::get<PreviewType>(got) == type);
}
void reject(const std::string& input) {
    BOOST_CHECK(std::holds_alternative<PreviewUnsupported>(identify(input)));
}
std::string little(unsigned n) {
    return { char(n), char(n >> 8), char(n >> 16), char(n >> 24) };
}
std::string riff(std::string type, std::string tag, std::string body) {
    auto chunk = type + tag + little(body.size()) + body;
    if (chunk.size() % 2) chunk.push_back(0);
    return "RIFF" + little(chunk.size()) + chunk;
}
std::string box(std::string tag, std::string body) {
    auto len = little(body.size() + 8);
    return std::string(len.rbegin(), len.rend()) + tag + body;
}
std::string track(std::string type) {
    return box("trak", box("mdia", box("hdlr", std::string(8, 0) + type + std::string(12, 0))));
}
}  // namespace

// 未到文件末尾时只接受仍能合法补全的码点，探测窗口之后的正文不参与判型。
BOOST_AUTO_TEST_CASE(utf8_boundary_and_active_documents) {
    for (auto s : { "", "\xef\xbb\xbf\t\r\n中文🍵", "<script>alert(1)</script>", "<?xml?><svg/>", "javascript:void(0)" })
        expect(s, PreviewType::PlainText);
    for (auto s : { "\x7f", "\x1f", "\xc2\x80", "\xc2\x9f", "\xc0\x80", "\xed\xa0\x80", "\xf4\x90\x80\x80", "\xf0\x90", "\x80", "%PDF-1.6", "\xef\xbb\xbf%PDF-", "PK\x03\x04", "Rar!" })
        reject(s);
    reject("a\0b"s);
    std::string prefix(kPreviewProbeBytes - 2, 'a');
    expect(prefix + "🍵", PreviewType::PlainText);
    reject(prefix + "\xf0\x90");
    reject(prefix + "\xf0\x8f\x80\x80");
    expect(prefix + "zz\0"s, PreviewType::PlainText);
}

// 保留已识别格式的失败结果，不能因首部可打印就按文本降级。
BOOST_AUTO_TEST_CASE(image_headers_and_declared_bounds) {
    auto jpg = "\xff\xd8\xff\xe0\0\2\xff\xc0\0\x0b\x08\0\1\0\1\1\1\x11\0"s;
    expect(jpg, PreviewType::Jpeg);
    reject(jpg.substr(0, jpg.size() - 1));
    jpg[5] = 0;
    reject(jpg);
    auto png = "\x89PNG\r\n\x1a\n\0\0\0\x0dIHDR\0\0\0\1\0\0\0\1\x08\6"s + std::string(7, 0);
    expect(png, PreviewType::Png);
    png[24] = 2;
    reject(png);
    auto gif = "GIF89a\1\0\1\0\x80\0\0"s;
    reject(gif);
    expect(gif + std::string(6, 0), PreviewType::Gif);
    reject("GIF87a");
    expect(riff("WEBP", "VP8L", "/\0\0\0\0"s), PreviewType::WebP);
    expect(riff("WEBP", "VP8X", std::string(10, 0)), PreviewType::WebP);
    expect(riff("WEBP", "VP8 ", "\x10\0\0\x9d\x01\x2a\x01\0\x01\0"s), PreviewType::WebP);
    reject(riff("WEBP", "VP8L", "/\0\0\0\xe0"s));
    reject("RIFFxxxxWEBP");
    reject(riff("AVI ", "LIST", "data"));
}

// 有效帧、采样参数和首包都需落在样本中，标签和无关容器不能独立授予预览资格。
BOOST_AUTO_TEST_CASE(audio_formats_and_corrupt_parameters) {
    auto mp3 = "\xff\xfb\x90\0"s + std::string(413, 0);
    auto id3 = "ID3\4\0\0\0\0\0\0"s;
    expect(mp3, PreviewType::Mp3);
    expect(id3 + mp3, PreviewType::Mp3);
    reject(id3);
    reject(mp3.substr(0, 416));
    mp3[2] = char(0x9c);
    reject(mp3);
    auto fmt = "\1\0\2\0"s + little(48000) + little(192000) + "\4\0\x10\0"s;
    expect(riff("WAVE", "fmt ", fmt), PreviewType::Wav);
    fmt[12] = 0;
    reject(riff("WAVE", "fmt ", fmt));
    auto flac = "fLaC\x80\0\0\x22\x10\0\x10\0"s + std::string(6, 0) + "\x0a\xc4\x42\xf0"s + std::string(20, 0);
    expect(flac, PreviewType::Flac);
    flac[7] = 0;
    reject(flac);
    auto page = "OggS\0\2"s + std::string(20, 0) + "\1\x13"s;
    auto opus = "OpusHead\1\2"s + std::string(9, 0);
    expect(page + opus, PreviewType::OggAudio);
    reject(page + "not audio");
    reject(page + std::string(19, 'x'));
    page.back() = 30;
    expect(page + "\1vorbis"s + little(0) + "\2" + little(48000) + std::string(12, 0) + "\xb8\1", PreviewType::OggAudio);
}

// 容器内出现 hdlr 文本不等于存在对应轨道，不能从未完整读到的轨道表推断纯音频。
BOOST_AUTO_TEST_CASE(mp4_brand_track_and_sample_boundaries) {
    auto iso = box("ftyp", "isom" + little(0));
    auto m4a = box("ftyp", "M4A " + little(0));
    auto audio = track("soun"), video = track("vide");
    expect(iso + box("moov", audio), PreviewType::Mp4Audio);
    expect(m4a + box("mdat", "audio"), PreviewType::Mp4Audio);
    expect(iso + box("moov", audio + video), PreviewType::Mp4Video);
    reject(m4a);
    reject(iso + box("mdat", video));
    reject(box("ftyp", "M4A " + little(0) + "M4V ") + box("mdat", "audio"));
    expect(m4a + box("mdat", std::string(kPreviewProbeBytes, 0)), PreviewType::Mp4Audio);
    reject(m4a + box("moov", video));
    reject(box("ftyp", "isom" + little(0) + "avif") + box("moov", video));
    reject(iso + box("moov", audio + box("trak", "bad")));
    reject(iso + box("moov", audio + box("free", std::string(kPreviewProbeBytes, 0)) + video));
    reject(iso + "\0\0\0\1moov"s + std::string(8, char(255)));
    reject(iso + box("mdat", std::string(kPreviewProbeBytes, 0)) + box("moov", audio));
}

// 流式 Segment 可未知长度。错误 DocType、纯音频和越过父元素的 TrackEntry 都应拒绝。
BOOST_AUTO_TEST_CASE(webm_requires_video_track) {
    auto file = "\x1a\x45\xdf\xa3\x87\x42\x82\x84webm\x18\x53\x80\x67\xff\x16\x54\xae\x6b\x85\xae\x83\x83\x81\x01"s;
    expect(file, PreviewType::WebMVideo);
    file.back() = 2;
    reject(file);
    file.back() = 1;
    file[8] = 'x';
    reject(file);
    file[8] = 'w';
    file[21] = char(0x84);
    reject(file);
    file[21] = 0;
    reject(file);
}
