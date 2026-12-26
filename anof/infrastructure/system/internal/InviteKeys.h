#pragma once
#include <anof/application/ports/ContentStore.h>
#include <anof/infrastructure/system/LinuxInviteKeyStore.h>

namespace anof::infrastructure::system::detail {
bool takeFreshKeySlot(const InitializationLease&);
Result<std::unique_ptr<InviteProtection>> loadInviteKey(int directory, InstanceId);
Result<std::unique_ptr<InviteProtection>> instanceProtection(const InstanceLease&, const ContentProtection* = nullptr);
const InviteProtection* capturedProtection(const InspectionCapture&);
}
