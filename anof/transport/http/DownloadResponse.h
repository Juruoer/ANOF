// 保留跨异步打开所需的条件头，描述响应范围和是否读取正文。

#pragma once
#include <anof/application/transfer/TransferCommands.h>
#include <anof/transport/http/IdentityRequest.h>
namespace anof::http {
/// 复制下载条件和范围请求头，供异步打开后求值。结果不借用请求，也不包含凭据。
/// 所选字段超过 100 个或值的总长度超过 64 KiB 时返回 InvalidArgument。
Parsed<muduox::net::HttpHeaders> copyDownloadConditions(const muduox::net::HttpHeaders&);
/// 描述下载响应的头部和要读取的内容区间。
/// content 决定是否从 offset 开始读取。length 缺省时省略长度头，HEAD 可以有长度而无正文。
struct DownloadResponse {
    muduox::net::HttpResponse headers{ false };
    std::optional<std::size_t> length;
    std::uint64_t offset = 0;
    bool content = false;
};
/// 根据已授权的内容描述和请求条件生成下载响应，确定状态、范围和是否读取正文。
/// 调度器完成授权和文件核对后才可调用。HEAD 保留表示头，不启动读取。
/// preview 只能取自本次打开的探测结果，缺省时返回附件。
Result<DownloadResponse> downloadResponse(const DownloadDescriptor&, const muduox::net::HttpHeaders&, bool head, RequestId, std::optional<PreviewType> preview = {});
}  // namespace anof::http
