#pragma once
#include <anof/application/ports/InviteProtection.h>

namespace anof::infrastructure::system {
Result<std::unique_ptr<InviteKeyStore>> makeLinuxInviteKeyStore();
}
