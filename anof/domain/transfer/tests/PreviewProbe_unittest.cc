// 用可逐字段改写的最小结构检查预览类型、歧义和截断。样本无需外部解码器。
#define BOOST_TEST_MODULE PreviewProbe
#include <anof/domain/transfer/PreviewProbe.h>
#include <tests/support/PreviewInputFixture.h>

#include <boost/test/unit_test.hpp>
#include <string>
using namespace anof;
using namespace anof::testing;
using namespace std::string_literals;

namespace {
ContentPresentation identify(const std::string& input) {
    PreviewInputFixture file;
    file.bytes = input;
    return PreviewProbe::identify(file).value();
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
    expect(iso + box("moov", audio + box("free", std::string(kPreviewProbeBytes, 0)) + video), PreviewType::Mp4Video);
    reject(iso + "\0\0\0\1moov"s + std::string(8, char(255)));
    expect(iso + box("mdat", std::string(kPreviewProbeBytes, 0)) + box("moov", audio), PreviewType::Mp4Audio);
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

// 从 BOM 决定字节序。采样边界上的高代理必须配对，后续正文无需全文扫描。
BOOST_AUTO_TEST_CASE(utf16_boundary_and_controls) {
    for (bool littleEndian : { false, true }) {
        auto encode = [&](std::u16string_view s) { return previewUtf16(s, littleEndian); };
        expect(encode(u"文本🍵\t\n"), PreviewType::Utf16Text);
        for (char16_t c : { 0, 1, 127, 128, 159, 0xd800, 0xdfff }) reject(encode(std::u16string(1, c)));
        reject(encode(u"ok") + "x");
        auto head = std::u16string(kPreviewProbeBytes / 2 - 2, u'a');
        expect(encode(head + u"🍵"), PreviewType::Utf16Text);
        head += char16_t(0xd800);
        reject(encode(head));
        reject(encode(head + u"z"));
    }
    reject("\xff\xfe\0\0"s);
    reject("\0\0\xfe\xff"s);
    reject("A\0B\0"s);
}

// ID3 长度和页脚必须能互相核对。改变第二帧码率允许，改变采样率或截短帧拒绝。
BOOST_AUTO_TEST_CASE(distant_tags_and_frame_consistency) {
    auto mp3 = previewMp3(300000);
    expect(mp3, PreviewType::Mp3);
    auto second = mp3.size() - 417;
    mp3[second + 2] = char(0x80);
    expect(mp3, PreviewType::Mp3);
    mp3[second + 2] = char(0x84);
    reject(mp3);
    mp3 = previewMp3(32756);
    expect(mp3, PreviewType::Mp3);
    mp3.pop_back();
    reject(mp3);
    for (unsigned i : { 3, 4, 5, 6, 7, 8, 9 }) {
        auto bad = previewMp3(1);
        bad[i] = char(255);
        reject(bad);
    }
    auto v4 = previewMp3(32753);
    v4[3] = 4;
    v4[5] = 16;
    v4.insert(32763, "3DI" + v4.substr(3, 7));
    expect(v4, PreviewType::Mp3);
    v4[32769] ^= 1;
    reject(v4);
    expect(previewJpeg(), PreviewType::Jpeg);
    reject(previewJpeg().substr(0, 32774));
    expect(previewWave(), PreviewType::Wav);
    auto bad = previewWave();
    bad[19] = char(255);
    reject(bad);
}

// 对较大的结构按绝对偏移定位，不能跳过第二条轨道或接受伪造的子结构。
BOOST_AUTO_TEST_CASE(remote_tracks_and_container_bounds) {
    auto video = track("vide"), audio = track("soun"), moov = box("moov", video);
    auto iso = box("ftyp", "mp42" + little(0) + "fake");
    expect(previewMovie(true, 180000), PreviewType::QuickTimeVideo);
    expect(previewMovie(false, 1300000), PreviewType::Mp4Video);
    expect(iso + box("moov", track("tmcd") + audio), PreviewType::Mp4Audio);
    expect(iso + box("free", std::string(32765 - iso.size() - 8, 0)) + moov, PreviewType::Mp4Video);
    expect(iso + "\0\0\0\1free\0\0\0\0\0\0\0\x10"s + moov, PreviewType::Mp4Video);
    expect(iso + "\0\0\0\0moov"s + video, PreviewType::Mp4Video);
    reject(iso + moov + moov);
    reject(iso + moov + "x");
    reject(iso + box("moov", track("meta")));
    reject(iso + box("moov", video + track("xxxx")));
    reject(iso + box("moov", "\0\0\0\0trak"s + video.substr(8)));
    reject(iso + box("moov", box("trak", audio.substr(8) + video.substr(8))));
    reject(box("ftyp", "qt  " + little(0)) + box("moov", audio));
    reject(box("ftyp", "avif" + little(0) + "mp42") + moov);
    reject(box("ftyp", "zzzz" + little(0) + "qt  ") + moov);
    reject(box("ftyp", "M4A " + little(0)) + box("mdat", std::string(70000, 0)) + moov);
    auto tracks = video;
    for (int i = 1; i < 64; ++i) tracks += audio;
    expect(iso + box("moov", tracks), PreviewType::Mp4Video);
    reject(iso + box("moov", tracks + audio));
    std::string padding;
    for (unsigned i = 0; i < 1019; ++i) padding += box("free", "");
    expect(iso + padding + moov, PreviewType::Mp4Video);
    reject(iso + padding + box("free", "") + moov);
}

// 每块最多读取一次，跨过大段正文不计入预算。预算耗尽与读失败同时发生时保留读错误。
BOOST_AUTO_TEST_CASE(probe_budget_and_faults) {
    PreviewInputFixture file;
    file.bytes = previewMovie(false, 200000);
    BOOST_REQUIRE(std::get<PreviewType>(PreviewProbe::identify(file).value()) == PreviewType::Mp4Video);
    BOOST_REQUIRE_EQUAL(file.reads.size(), 3U);
    BOOST_CHECK_EQUAL(file.reads.back().offset().value(), 7 * kPreviewProbeBytes);
    file.reads.clear();
    file.latency = std::chrono::milliseconds(250);
    BOOST_CHECK(std::holds_alternative<PreviewUnsupported>(PreviewProbe::identify(file).value()));
    BOOST_CHECK_EQUAL(file.reads.size(), 2U);
    file.logicalSize = file.size();
    for (bool shortRead : { false, true }) {
        file.reads.clear();
        file.onRead = [&](PreviewRead part) -> Result<std::string_view> {
            if (!part.offset().value()) return std::string_view(file.bytes).substr(0, part.count());
            if (shortRead) return std::string_view{};
            return ErrorCode::Retryable;
        };
        auto failed = PreviewProbe::identify(file);
        BOOST_REQUIRE(!failed);
        BOOST_CHECK(failed.error().code == (shortRead ? ErrorCode::IntegrityError : ErrorCode::Retryable));
    }
    file = {};
    file.bytes = box("ftyp", "isom" + little(0));
    for (int i = 0; i < 16; ++i) file.bytes += box("free", std::string(kPreviewProbeBytes - 8, 0));
    file.bytes += box("moov", track("vide"));
    BOOST_CHECK(std::holds_alternative<PreviewUnsupported>(PreviewProbe::identify(file).value()));
    BOOST_REQUIRE_EQUAL(file.reads.size(), 16U);
    for (unsigned i = 0; i < 16; ++i) BOOST_CHECK_EQUAL(file.reads[i].offset().value(), i * kPreviewProbeBytes);
}
