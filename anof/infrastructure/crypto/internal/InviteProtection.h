#pragma once
#include <anof/application/ports/InviteProtection.h>
#include <anof/infrastructure/crypto/internal/SecretBuffer.h>

namespace anof::infrastructure::crypto::detail {
using InviteKey = SecretBuffer<unsigned char, 32>;
InviteKeyId identify(InstanceId, const InviteKey&);
std::unique_ptr<InviteProtection> protect(InstanceId, const InviteKey&);
}
