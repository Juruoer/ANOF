#pragma once
#include <anof/application/ports/ContentStore.h>
#include <anof/application/ports/OfflineInstanceAccess.h>
namespace anof::infrastructure::system {
Result<std::unique_ptr<OfflineInstanceAccess>> makeLinuxOfflineInstanceAccess(const ContentProtection&);
Result<std::unique_ptr<OfflineInstanceAccess>> makeLinuxOfflineInstanceAccess();
}
