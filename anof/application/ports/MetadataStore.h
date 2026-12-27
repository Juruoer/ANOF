// 为元数据用例创建有明确结束边界的读快照或写事务。

#pragma once

#include <anof/application/ports/MetadataReadSnapshot.h>
#include <anof/application/ports/MetadataTransaction.h>

#include <memory>

namespace anof {

/// 为一次用例提供共享快照或事务，仓储引用不能比所属快照活得更久。
class MetadataStore {
public:
    virtual ~MetadataStore() = default;

    /// 读取期间各仓储共享快照。写事务必须从授权检查到提交始终提供隔离或冲突检测。
    /// store 必须活得比事务久；不允许同一 store 上嵌套事务（InvalidArgument）。
    /// 独立 store 可连接同一后端，以验证真实并发；繁忙时可返回 Retryable。
    virtual Result<std::unique_ptr<MetadataReadSnapshot>> beginRead() = 0;

    /// 为授权、业务写入与审计开启同一事务，提交前不得等待外部工作。
    virtual Result<std::unique_ptr<MetadataTransaction>> beginWrite() = 0;
};

}  // namespace anof
