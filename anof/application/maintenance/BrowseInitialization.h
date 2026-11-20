#pragma once
#include <anof/domain/instance/InstanceFormat.h>

namespace anof {
// 当前浏览数据初始化契约；与InitializationIdentity保持一致。
struct BrowseInitializationContract {
    static constexpr std::int64_t schemaVersion = kInstanceSchemaVersion;
    static constexpr std::int64_t formatVersion = kInstanceFormatVersion;
    static constexpr std::int64_t backupFormatVersion = 1;
    // schema6增加trash路径与upload可见性；不迁移旧实例，不增加持久化游标签名密钥。
};
}  // namespace anof
