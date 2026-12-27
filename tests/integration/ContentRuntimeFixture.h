// 为真实传输测试准备内容保护配置和运行资源。

#pragma once
#include <tests/integration/HttpInstanceFixture.h>
#include <tests/integration/TestContentKey.h>

namespace {
// 测试密钥先于实例创建，直到实例析构后才删除，重启期间使用同一份密钥。
struct ContentFixture : TestKey, Fixture {
    explicit ContentFixture(bool encrypted, std::int64_t budget = 1048576)
        : TestKey(encrypted), Fixture(budget, false, "127.0.0.1", 32, {}, encrypted ? ContentConfiguration{ ContentFormat::XChaCha20Poly1305V1, key } : ContentConfiguration{}) {}
};
}  // namespace
