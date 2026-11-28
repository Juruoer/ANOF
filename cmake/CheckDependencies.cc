#include <apps/anof/RuntimeDependencies.h>
#include <sqlite3.h>
#include <cstdio>
int main() {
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
