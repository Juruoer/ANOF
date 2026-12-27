// 声明库初始化及令牌摘要所需的局部调用接口。

#pragma once

#include <anof/core/Result.h>
#include <anof/domain/identity/SessionDigest.h>

#include <string_view>

namespace anof::infrastructure::crypto::detail {

/// 执行一次 libsodium 初始化的函数。测试只在单次调用中替换它，不安装全局回调。
using SodiumInitializer = int (*)();
/// 同步写入 32 字节摘要，返回非零表示计算失败。
using Sha256 = int (*)(unsigned char*, const unsigned char*, unsigned long long);
/// 初始化 libsodium。首次与重复初始化均可成功，失败时不得继续使用密码库。
Result<void> initializeSodium();
/// 同步调用给定初始化器，不保存函数指针。
Result<void> initializeSodiumWith(SodiumInitializer initialize);

/// 解码规范令牌并用指定摘要函数生成会话查询键。调用前须完成 libsodium 初始化。
Result<SessionDigest> digestBearerWith(std::string_view token, Sha256 sha256);

}  // namespace anof::infrastructure::crypto::detail
