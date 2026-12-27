// 在配置阶段核对数据库与内容保护依赖的编译及运行条件。

#include <apps/anof/RuntimeDependencies.h>
#include <sodium.h>
#include <sqlite3.h>

#include <cstdio>
int main() {
    static_assert(crypto_aead_xchacha20poly1305_ietf_KEYBYTES == 32 &&
                  crypto_aead_xchacha20poly1305_ietf_NPUBBYTES == 24 &&
                  crypto_aead_xchacha20poly1305_ietf_ABYTES == 16);
    if (sodium_init() < 0 || crypto_aead_xchacha20poly1305_ietf_keybytes() != 32 ||
        crypto_aead_xchacha20poly1305_ietf_npubbytes() != 24 || crypto_aead_xchacha20poly1305_ietf_abytes() != 16)
        return 1;
    std::printf("libsodium runtime=%s\n", sodium_version_string());
    std::printf("SQLite headers=%s runtime=%s\n", SQLITE_VERSION, sqlite3_libversion());
    if (SQLITE_VERSION_NUMBER != sqlite3_libversion_number()) {
        std::fputs("SQLite header/library version mismatch\n", stderr);
        return 1;
    }
    if (const char* error = anof::app::runtimeDependencyFailure()) {
        std::fprintf(stderr, "%s\n", error);
        return 1;
    }
    return 0;
}
