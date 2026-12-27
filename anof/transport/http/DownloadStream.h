// 建立已复制请求条件的内容读取回调。

#pragma once
#include <anof/application/ports/TransferDispatcher.h>
#include <muduox/net/http/HttpResponseWriter.h>
namespace anof::http {
/// 创建下载请求回调，在输入结束后异步打开内容，按返回的描述处理 GET 或 HEAD。
/// 回调按值保留条件头，调度器和就绪回调依赖须活过在途工作。
muduox::net::HttpStreamCallback makeDownloadStream(TransferDispatcher&, RequestContext, OpenDownloadCommand,
                                                   muduox::net::HttpHeaders conditions, std::function<bool()> ready);
}  // namespace anof::http
