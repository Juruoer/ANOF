// 从同一视图读取实例与邀请密钥的绑定，防止跨实例使用受保护的邀请码。

#pragma once

#include <anof/application/ports/InstanceSettingsRepository.h>
#include <anof/application/ports/InviteHistoryRepository.h>
#include <anof/application/ports/InviteProtection.h>

namespace anof {
/// 将邀请码保护对象绑定到对应实例及密钥，防止交叉使用。
struct InviteBinding {
    InstanceId instance;
    InviteKeyId key;

    /// 同时核对实例和密钥标识，只匹配其一不足以使用当前保护对象。
    bool matches(const InviteProtection& protection) const noexcept {
        return instance == protection.instance() && key.bytes == protection.keyId().bytes;
    }
};

/// 两个仓储必须来自同一元数据视图。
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
