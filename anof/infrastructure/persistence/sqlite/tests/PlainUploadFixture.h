#pragma once

#include <anof/application/ports/ContentStore.h>
#include <anof/application/ports/TransferMetadataStore.h>

namespace anof::infrastructure::sqlite {
inline ContentId plainId(const Upload& u) { return ContentId::parse(u.id.toString()).value(); }
inline Result<void> registerPlain(TransferTransaction& tx, const Upload& u) {
    return dynamic_cast<ContentRepository&>(tx).registerContent(u.id, { plainId(u), ContentFormat::Plain, u.original.length });
}
}  // namespace anof::infrastructure::sqlite
