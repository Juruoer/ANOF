#pragma once
#include <anof/application/ports/ContentStore.h>
#include <anof/application/ports/MaintenanceFileStore.h>
namespace anof::infrastructure::storage {
Result<Sha256> contentTailPostcondition(const TruncateUnconfirmedTail&);
// 只读 FSCK 可额外借用捕获副本上的 ContentReader，调用方维持其寿命。
Result<std::unique_ptr<MaintenanceFileStore>> makeLocalMaintenanceFileStore(const ContentProtection&, ContentReader* capture = nullptr);
Result<std::unique_ptr<MaintenanceFileStore>> makeLocalMaintenanceFileStore();
}
