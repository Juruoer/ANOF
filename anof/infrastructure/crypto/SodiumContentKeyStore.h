#pragma once
#include <anof/application/ports/ContentStore.h>

namespace anof::infrastructure::crypto {
Result<std::unique_ptr<ContentKeyStore>> makeSodiumContentKeyStore();
Result<std::unique_ptr<ContentIdGenerator>> makeSodiumContentIdGenerator();
}  // namespace anof::infrastructure::crypto
