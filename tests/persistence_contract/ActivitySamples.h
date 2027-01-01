// 给不同后端提供同时间多来源记录、失败写入和可独立手算的存储样本。
#pragma once
#include <anof/application/ports/ActivityRepository.h>
#include <tests/persistence_contract/TestMetadataBackend.h>

#include <array>
#include <string>

namespace anof::testing {
/// 三条记录分别来自身份、注销和策略表，刻意复用表内序号。
inline std::array<ActivityPosition, 3> simultaneousEvents(UtcTime at) {
    return { { { at, ActivitySource::Identity, {} }, { at, ActivitySource::Deletion, {} }, { at, ActivitySource::Policy, {} } } };
}
/// 模拟验密期间版本变化、持久化失败或成功追加一次。
struct SampleWriter final : FailedLoginRepository {
    bool current = true;
    std::optional<ErrorCode> failure;
    std::optional<FailedLoginSample> written;
    Result<bool> appendIfCurrent(const FailedLoginSample& value) override {
        if (failure) return *failure;
        if (!current) return false;
        written = value;
        return true;
    }
};

/// 为明文元数据夹具准备两个私有空间和公共根。后端按回收根展开成员。
/// 只设置文件树及逻辑额度，物理总账、在途上传与加密内容由相应后端夹具另行添加。
inline MetadataSeed sharedTreeSeed(UserId first, UserId second, UtcTime at) {
    MetadataSeed seed;
    seed.users = { { { first, UserRole::Administrator, {} }, true }, { { second, UserRole::Member, {} }, true } };
    const auto id = [](int i) { return "00000000-0000-4000-8000-0000000000" + std::to_string(i); };
    const auto node = [&](int i) { return NodeId::parse(id(i)).value(); };
    const auto a = BlobId::parse(id(10)).value(), b = BlobId::parse(id(11)).value(), c = BlobId::parse(id(12)).value();
    const auto bytes = [](int value) { return ByteCount::from(value).value(); };
    const auto nodes = [](int value) { return NodeCount::from(value).value(); };
    seed.blobs = { { a, bytes(32769), {} }, { b, bytes(32769), {} }, { c, {}, {} } };
    const auto home = SpaceId::parse(id(20)).value(), other = SpaceId::parse(id(21)).value(), common = SpaceId::parse(id(22)).value();
    seed.spaces = { { home, SpaceKind::Private, first, node(30) }, { other, SpaceKind::Private, second, node(31) }, { common, SpaceKind::Public, {}, node(32) } };
    seed.nodes = {
        { { node(30), home, {}, "", first, {}, at, at }, {}, false },
        { { node(31), other, {}, "", second, {}, at, at }, {}, false },
        { { node(32), common, {}, "", first, {}, at, at }, {}, false },
        { { node(33), home, node(30), "live", first, {}, at, at }, {}, false },
        { { node(34), home, node(33), "A", first, {}, at, at }, a, false },
        { { node(35), home, node(33), "B", first, {}, at, at }, b, false },
        { { node(36), home, node(33), "C", first, {}, at, at }, c, false },
        { { node(37), other, node(31), "removed", second, {}, at, at }, {}, true },
        { { node(38), other, node(37), "nested", second, {}, at, at }, {}, false },
        { { node(39), other, node(37), "saved", second, {}, at, at }, a, false },
        { { node(40), other, node(38), "copy", second, {}, at, at }, a, false }
    };
    const QuotaDelta limit{ bytes(100000), nodes(100) };
    const QuotaState personal{ limit, { bytes(65538), nodes(5) }, {} };
    seed.quotas = { { SpaceQuota{ home }, personal }, { SpaceQuota{ other }, personal }, { SpaceQuota{ common }, { limit, { {}, nodes(1) }, {} } }, { PublicContributionQuota{ common, first }, { limit, { {}, nodes(1) }, {} } }, { PublicContributionQuota{ common, second }, { limit, {}, {} } } };
    return seed;
}

/// A、B 内容相同但对象独立，C 为空。回收树的父子目录各持有一个 A 的引用。
/// 对照值直接按字节给出，避免调用被测计费公式得出期望值。
inline StorageComposition sharedTreeSample(UtcTime now, bool encrypted) {
    auto n = [](int v) { return NodeCount::from(v).value(); };
    auto b = [](int v) { return ByteCount::from(v).value(); };
    return { now, { n(3), n(1), b(65538) }, { n(2), n(2), b(65538) }, { n(3), n(1), b(65538), b(encrypted ? 688 : 0), b(encrypted ? 96 : 0) }, { n(1), b(4), b(6) }, { b(100000), b(encrypted ? 66322 : 65538), b(encrypted ? 299 : 10), {} }, {} };
}
}  // namespace anof::testing
