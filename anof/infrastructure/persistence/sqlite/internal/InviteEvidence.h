#pragma once
#include <anof/infrastructure/persistence/sqlite/SqliteConnection.h>
#include <anof/infrastructure/system/internal/InviteKeys.h>

namespace anof::infrastructure::sqlite::detail {
Result<void> bindInviteKey(SqliteConnection&, const InviteKeyId&);
Result<void> verifyInvites(SqliteConnection&, const InviteProtection&, const std::atomic<bool>* cancelled = nullptr);
}
