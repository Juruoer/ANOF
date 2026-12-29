// 为仓储测试装载一致的管理员、空间和初始账目，分离真实文件引导测试。

#pragma once
#include <anof/infrastructure/persistence/sqlite/SqliteInstanceBootstrap.h>
#include <anof/infrastructure/persistence/sqlite/SqliteMetadataTransaction.h>
#include <anof/infrastructure/persistence/sqlite/SqliteSchema.h>
#include <anof/infrastructure/persistence/sqlite/internal/InviteEvidence.h>
#include <anof/infrastructure/persistence/sqlite/internal/ShareEvidence.h>
#include <anof/infrastructure/system/internal/InstanceFiles.h>
#include <anof/infrastructure/system/internal/ShareKeys.h>
#include <fcntl.h>
#include <sys/random.h>
#include <unistd.h>

#include <boost/test/unit_test.hpp>

namespace anof::infrastructure::sqlite::testing {
/// 生成与固定种子匹配的实例标记文本。
inline std::string bootstrapFormat() {
    return "{\"instance_id\":\"12345678-1234-4234-8234-123456789abc\",\"format_version\":" +
           std::to_string(kContentInstanceFormat) + ",\"content_format\":0,\"key_id\":null}";
}
inline constexpr PasswordHashLimits bootstrapBudget{ 8192, 1, 1 };
/// 按序号生成可重复的类型化测试身份。
template <typename T>
T bootstrapId(unsigned n) {
    std::string text = "12345678-1234-4234-8234-123456789ab0";
    text.back() = "0123456789abcdef"[n];
    return T::parse(text).value();
}
/// 提供相互匹配的管理员、空间、根和额度。
inline BootstrapSeed bootstrapSeed() {
    const QuotaDelta quota{ ByteCount::from(1024).value(), NodeCount::from(10).value() };
    return { { bootstrapId<InstanceId>(12), bootstrapId<OperationId>(1) },
             bootstrapId<UserId>(2),
             LoginName::parse("admin").value(),
             DisplayName::parse("Administrator").value(),
             EncodedPasswordHash::parse(
                 "$argon2id$v=19$m=8192,t=1,p=1$AAAAAAAAAAAAAAAAAAAAAA$AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA",
                 bootstrapBudget)
                 .value(),
             bootstrapId<SpaceId>(3),
             bootstrapId<SpaceId>(4),
             bootstrapId<NodeId>(5),
             bootstrapId<NodeId>(6),
             { quota, quota, quota },
             UserLimit::from(10).value(),
             bootstrapId<RequestId>(7),
             UtcTime{ std::chrono::microseconds{ 123 } } };
}
/// 为只移交一次的凭据构造独立副本。
inline BootstrapSeed copyBootstrapSeed(const BootstrapSeed& seed) {
    return { seed.identity, seed.adminUserId, seed.adminLogin, seed.adminDisplayName,
             EncodedPasswordHash::parse(seed.encodedPassword.view(), bootstrapBudget).value(),
             seed.publicSpaceId, seed.privateSpaceId, seed.publicRootId, seed.privateRootId,
             seed.quotas, seed.maxUsers, seed.requestId, seed.createdAt };
}
/// 只装载当前数据库所需的业务行，不模拟发布实例文件。
inline void seedBootstrappedTestDatabase(const std::filesystem::path& path, SqliteConnection& db, ContentBinding content = {}) {
    auto seed = bootstrapSeed();
    auto directory = system::detail::openInstanceRoot(path.parent_path());
    BOOST_REQUIRE(directory);
    const auto parent = directory.value().rootFd.get();
    system::detail::OwnedFd file(::openat(parent, "invite.key", O_CREAT | O_EXCL | O_WRONLY | O_NOFOLLOW | O_CLOEXEC, 0600));
    BOOST_REQUIRE(file.get() >= 0);
    std::array<unsigned char, 32> random{};
    BOOST_REQUIRE_EQUAL(::getrandom(random.data(), random.size(), 0), 32);
    BOOST_REQUIRE_EQUAL(::write(file.get(), random.data(), random.size()), 32);
    auto protection = system::detail::loadInviteKey(parent, seed.identity.instanceId);
    BOOST_REQUIRE(protection);
    BOOST_REQUIRE(detail::bindInviteKey(db, protection.value()->keyId()));
    {
        system::detail::OwnedFd share(::openat(parent, "share.key", O_CREAT | O_EXCL | O_WRONLY | O_NOFOLLOW | O_CLOEXEC, 0600));
        BOOST_REQUIRE(share.get() >= 0);
        BOOST_REQUIRE_EQUAL(::getrandom(random.data(), random.size(), 0), 32);
        BOOST_REQUIRE_EQUAL(::write(share.get(), random.data(), random.size()), 32);
        auto key = system::detail::loadShareKey(parent, seed.identity.instanceId);
        BOOST_REQUIRE(key);
        BOOST_REQUIRE(detail::bindShareKey(db, key.value()->keyId()));
    }
    auto nodes = initialNodeAccounting(seed);
    BOOST_REQUIRE(nodes);
    bool active = false;
    SqliteMetadataTransaction tx(db, active, bootstrapBudget);
    BOOST_REQUIRE(tx.begin());
    BOOST_REQUIRE(tx.users().insert({ { seed.adminUserId, seed.adminLogin, seed.adminDisplayName, UserRole::Administrator, true,
                                        AuthEpoch{}, Revision{}, seed.createdAt, seed.createdAt },
                                      std::move(seed.encodedPassword),
                                      PasswordVersion{} }));
    BOOST_REQUIRE(tx.settings().insertBootstrap({ seed.identity.instanceId, seed.identity.operationId, seed.createdAt, seed.maxUsers,
                                                  seed.quotas.privateSpace, seed.quotas.contribution, Revision{} }));
    BOOST_REQUIRE(tx.insertContentBinding(content));
    const QuotaSnapshot quota{
        { seed.quotas.privateSpace, { ByteCount{}, NodeCount::from(1).value() }, { ByteCount{}, NodeCount{} } },
        Revision{}
    };
    for (auto space : { Space{ seed.publicSpaceId, SpaceKind::Public, std::nullopt, seed.publicRootId },
                        Space{ seed.privateSpaceId, SpaceKind::Private, seed.adminUserId, seed.privateRootId } }) {
        BOOST_REQUIRE(tx.spaces().insert(space));
        BOOST_REQUIRE(tx.nodes().insertRoot({ space.rootNodeId, space.id, seed.adminUserId, seed.createdAt }));
        BOOST_REQUIRE(tx.quotas().insert(SpaceQuota{ space.id }, quota));
    }
    BOOST_REQUIRE(tx.quotas().insert(PublicContributionQuota{ seed.publicSpaceId, seed.adminUserId }, quota));
    BOOST_REQUIRE(tx.identityAudit().append(
        { seed.requestId, seed.createdAt, InstanceInitialized{ seed.adminUserId, seed.identity.instanceId } }));
    BOOST_REQUIRE(db.execute("INSERT INTO storage_accounting VALUES(1,1024,0,0,1)"));
    BOOST_REQUIRE(db.execute("INSERT INTO node_accounting VALUES(1," + std::to_string(nodes.value().used.value()) + ",0,1)"));
    BOOST_REQUIRE(tx.commit());
}

/// 既有维护回归只需当前已引导库；真正的文件+数据库初始化由 Bootstrap 专项覆盖。
inline void createBootstrappedTestDatabase(const std::filesystem::path& path, ContentBinding content = {}) {
    BOOST_REQUIRE(createSqliteDatabase(path));
    auto db = openSqliteDatabase(path);
    BOOST_REQUIRE(db);
    seedBootstrappedTestDatabase(path, *db.value(), content);
}
}  // namespace anof::infrastructure::sqlite::testing
