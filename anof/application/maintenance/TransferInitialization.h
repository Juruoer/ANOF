// 区分初始化传入的传输预算与写入数据库的引导值。

#pragma once
#include <anof/application/maintenance/Initialization.h>
#include <anof/domain/transfer/TransferValues.h>

namespace anof {
/// 当前初始化入口要求显式预算；磁盘余量统一通过 InstanceConfiguration 传递。
struct TransferInitOptions {
    TransferInitOptions(InitOptions options, ByteCount budget)
        : instance(std::move(options)), contentBudget(budget) {}
    InitOptions instance;
    ByteCount contentBudget;
};

/// 在基础引导数据之外携带传输账目所需的初始参数。
struct TransferBootstrapSeed {
    TransferBootstrapSeed(BootstrapSeed seed, ByteCount budget)
        : identity(std::move(seed)), contentBudget(budget) {}
    BootstrapSeed identity;
    ByteCount contentBudget;
};
}  // namespace anof
