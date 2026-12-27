// 从已解析的 PATCH 头建立按块推进的追加流。

#pragma once
#include <anof/application/ports/TransferDispatcher.h>
#include <muduox/net/http/HttpResponseWriter.h>
namespace anof::http {
/// 创建处理一次 PATCH 追加的回调工厂。异步准备成功后才开始消费输入。
/// 工厂按值保存命令和上下文，借用的调度器及其所属循环须存活到 HTTP 清理和在途任务完成。
muduox::net::HttpStreamCallback makeUploadPatchStream(UploadDispatcher&, RequestContext, PreparePatchCommand);
}  // namespace anof::http
