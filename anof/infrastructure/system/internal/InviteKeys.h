#pragma once
#include <anof/infrastructure/system/LinuxInviteKeyStore.h>

namespace anof::infrastructure::system::detail {
bool takeFreshKeySlot(const InitializationLease&);
Result<std::unique_ptr<InviteProtection>> loadInviteKey(int directory, InstanceId);
Result<std::unique_ptr<InviteProtection>> instanceProtection(const InstanceLease&);
const InviteProtection* capturedProtection(const InspectionCapture&);
}
