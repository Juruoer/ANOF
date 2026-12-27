// 在上传测试中为明文记录登记可预测的内容身份。

#pragma once

#include <anof/application/ports/ContentStore.h>
#include <anof/application/ports/TransferMetadataStore.h>

namespace anof::infrastructure::sqlite {
/// 只在夹具中复用上传标识字节，使关联的内容可预知。
inline ContentId plainId(const Upload& u) { return ContentId::parse(u.id.toString()).value(); }
/// 通过同一上传事务建立初始明文确认点。
inline Result<void> registerPlain(TransferTransaction& tx, const Upload& u) {
    return dynamic_cast<ContentRepository&>(tx).registerContent(u.id, { plainId(u), ContentFormat::Plain, u.original.length });
}
}  // namespace anof::infrastructure::sqlite
