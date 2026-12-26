#pragma once
#include <tests/integration/HttpInstanceFixture.h>

#include <tests/integration/TestContentKey.h>

namespace {
struct ContentFixture : TestKey, Fixture {
    explicit ContentFixture(bool encrypted, std::int64_t budget = 1048576)
        : TestKey(encrypted), Fixture(budget, false, "127.0.0.1", 32, {},
              encrypted ? ContentConfiguration{ ContentFormat::XChaCha20Poly1305V1, key } : ContentConfiguration{}) {}
};
}  // namespace
