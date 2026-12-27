// 提供从会话令牌计算持久化查询键的入口。

#pragma once

#include <anof/application/ports/SessionTokenCodec.h>

#include <memory>

namespace anof::infrastructure::crypto {

/// 创建将会话令牌转换为查询摘要的编码器。工厂接受 libsodium 首次或重复初始化成功。
/// 可报告的构造失败返回 InternalError，不返回空的成功值。
/// 调用方持有到 HTTP 清理及迟到任务观测结束；不保留借用的 token。
Result<std::unique_ptr<SessionTokenCodec>> makeSodiumSessionTokenCodec();

}  // namespace anof::infrastructure::crypto
