// 建立含管理员、成员与私有空间的注销测试实例。

#pragma once
#include <anof/infrastructure/config/internal/ConfigurationText.h>
#include <anof/infrastructure/persistence/sqlite/SqliteMetadataStore.h>
#include <anof/infrastructure/persistence/sqlite/tests/BootstrapFixture.h>
#include <anof/infrastructure/system/internal/InitializationFiles.h>
#include <tests/persistence_contract/TestAccountDeletionBackend.h>

#include <cstdlib>
#include <fstream>

namespace anof::infrastructure::sqlite::testing {
/// 为共享契约和局部故障测试建立可从新连接再次检查的实例。
struct DeletionFixture {
    std::filesystem::path root;
    anof::testing::DeletionFixtureAccounts accounts;
    explicit DeletionFixture(UserId member = bootstrapId<UserId>(8), ContentConfiguration configuration = {}, ContentBinding binding = {})
        : accounts{ bootstrapId<UserId>(2),
                    { member,
                      LoginName::parse("member").value(),
                      DisplayName::parse("Member").value(),
                      UserRole::Member,
                      true,
                      {},
                      {},
                      UtcTime{ std::chrono::microseconds{ 200 } },
                      UtcTime{ std::chrono::microseconds{ 200 } } },
                    bootstrapId<SpaceId>(9),
                    { SessionDigest(std::array<std::uint8_t, 32>{}), CredentialMode::Bearer },
                    UtcTime{ std::chrono::microseconds{ 200 } } } {
        char path[] = "/tmp/anof-deletion-XXXXXX";
        auto* p = mkdtemp(path);
        BOOST_REQUIRE(p);
        root = p;
        std::filesystem::create_directory(root / ".anof");
        std::filesystem::permissions(root / ".anof", std::filesystem::perms::owner_all);
        for (const auto* name : { "objects", "uploads", "quarantine" }) {
            std::filesystem::create_directory(root / ".anof" / name);
            std::filesystem::permissions(root / ".anof" / name, std::filesystem::perms::owner_all);
        }
        InstanceConfiguration config;
        config.developmentHttp = true;
        config.content = configuration;
        auto text = anof::infrastructure::config::detail::serializeConfiguration(config);
        BOOST_REQUIRE(text);
        std::ofstream(root / ".anof/config.toml") << text.value();
        std::ofstream(root / ".anof/instance.lock").close();
        for (const auto* name : { "config.toml", "instance.lock" })
            std::filesystem::permissions(root / ".anof" / name, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
        createBootstrappedTestDatabase(database(), binding);
        std::ofstream(root / ".anof/instance.json") << system::detail::formatText({ bootstrapId<InstanceId>(12), bootstrapId<OperationId>(1), binding });
        std::filesystem::permissions(root / ".anof/instance.json", std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
        auto store = openSqliteAccountDeletionStore(database(), { bootstrapBudget, {} });
        BOOST_REQUIRE(store);
        auto tx = store.value()->beginDeletionWrite();
        BOOST_REQUIRE(tx);
        auto seed = bootstrapSeed();
        BOOST_REQUIRE(tx.value()->users().insert({ accounts.member, std::move(seed.encodedPassword), {} }));
        BOOST_REQUIRE(tx.value()->spaces().insert({ accounts.privateSpace, SpaceKind::Private, accounts.member.id, bootstrapId<NodeId>(10) }));
        BOOST_REQUIRE(tx.value()->nodes().insertRoot({ bootstrapId<NodeId>(10), accounts.privateSpace, accounts.member.id, accounts.now }));
        const QuotaDelta limit{ ByteCount::from(100000).value(), NodeCount::from(10000).value() };
        BOOST_REQUIRE(tx.value()->quotas().insert(SpaceQuota{ accounts.privateSpace },
                                                  { { limit, { {}, NodeCount::from(1).value() }, {} }, {} }));
        BOOST_REQUIRE(tx.value()->quotas().insert(PublicContributionQuota{ seed.publicSpaceId, accounts.member.id }, { { limit, {}, {} }, {} }));
        BOOST_REQUIRE(tx.value()->nodeAccounting().chargeUsed(NodeCount::from(1).value()));
        BOOST_REQUIRE(tx.value()->sessions().insert({ accounts.memberSession.digest,
                                                      accounts.member.id,
                                                      {},
                                                      CredentialMode::Bearer,
                                                      accounts.now,
                                                      accounts.now + std::chrono::hours(1),
                                                      LoginOrigin{ AuthenticationSource::ipv4({ 192, 0, 2, 1 }), {} } }));
        BOOST_REQUIRE(tx.value()->commit());
    }
    std::filesystem::path database() const { return root / ".anof/metadata.sqlite3"; }
    ~DeletionFixture() {
        std::error_code error;
        std::filesystem::remove_all(root, error);
    }
};
}  // namespace anof::infrastructure::sqlite::testing
