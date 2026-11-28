#include <apps/anof/RuntimeDependencies.h>
#include <anof/build/DependencyPolicy.h>
#include <sqlite3.h>

namespace anof::app {
const char* runtimeDependencyFailure() noexcept {
    const int sqlite = sqlite3_libversion_number();
    if (sqlite < kMinimumSqliteVersion || sqlite >= 4000000 || !sqlite3_threadsafe())
        return "UNSUPPORTED_SQLITE_RUNTIME";
    return nullptr;
}
}  // namespace anof::app
