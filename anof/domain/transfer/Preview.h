// 文件探测和读取共用的领域值。媒体类型与 HTTP 头的映射由传输层负责。
#pragma once

#include <cstddef>
#include <variant>

namespace anof {
/// 探测块的最大原文字节数。首块从零开始，不受正文 Range 影响。
inline constexpr std::size_t kPreviewProbeBytes = 32 * 1024;

/// 读取目的与是否需要正文相互独立，预览和附件共用传输资源。
enum class ContentPurpose { Attachment,
                            Preview };

/// 只列出可以安全返回的类别。容器可识别不保证播放器具备相应解码器。
enum class PreviewType { PlainText,
                         Jpeg,
                         Png,
                         Gif,
                         WebP,
                         Mp3,
                         Wav,
                         Flac,
                         OggAudio,
                         Mp4Audio,
                         Mp4Video,
                         WebMVideo,
                         QuickTimeVideo,
                         Utf16Text };

/// 已授权并成功读取样本，但没有可靠的预览类型。存储故障走普通错误通道。
struct PreviewUnsupported {};
/// 附件无需探测。预览失败禁止自动改为附件。
struct Attachment {};
/// 区分附件、可预览内容和不支持的格式，只有前两种允许交付正文。
using ContentPresentation = std::variant<Attachment, PreviewType, PreviewUnsupported>;
}  // namespace anof
