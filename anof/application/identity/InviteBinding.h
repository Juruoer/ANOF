#pragma once

#include <anof/application/ports/InstanceSettingsRepository.h>
#include <anof/application/ports/InviteHistoryRepository.h>
#include <anof/application/ports/InviteProtection.h>

namespace anof {
struct InviteBinding {
    InstanceId instance;
    InviteKeyId key;

    bool matches(const InviteProtection& protection) const noexcept {
        return instance == protection.instance() && key.bytes == protection.keyId().bytes;
    }
};

// Both repositories belong to the same metadata view.
template <class View>
Result<InviteBinding> readInviteBinding(View& view) {
    auto* invites = dynamic_cast<InviteHistoryReader*>(&view.invites());
    if (!invites) return ErrorCode::InternalError;
    auto settings = view.settings().get();
    if (!settings) return settings.error();
    if (!settings.value()) return ErrorCode::IntegrityError;
    auto key = invites->inviteKeyId();
    if (!key) return key.error();
    return InviteBinding{ settings.value()->instanceId, key.value() };
}
}  // namespace anof
