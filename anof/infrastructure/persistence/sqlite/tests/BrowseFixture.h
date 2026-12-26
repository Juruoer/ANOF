#pragma once
#include <anof/infrastructure/persistence/sqlite/SqliteMetadataStoreInternal.h>
#include <anof/infrastructure/persistence/sqlite/SqliteSchema.h>
#include <anof/infrastructure/persistence/sqlite/SqliteStatement.h>
#include <anof/infrastructure/persistence/sqlite/tests/BootstrapFixture.h>

#include <cstdlib>
#include <filesystem>
namespace anof::infrastructure::sqlite::testing {
struct BrowseFixture {
    std::filesystem::path root;
    std::unique_ptr<SqliteConnection> db;
    std::unique_ptr<detail::MetadataStoreImpl> store;
    BrowseFixture() {
        char pattern[] = "/tmp/anof-browse-XXXXXX";
        const auto* directory = mkdtemp(pattern);
        BOOST_REQUIRE(directory);
        root = directory;
        auto opened = SqliteConnection::open(root / "db", {}, SqliteOpenMode::Create);
        BOOST_REQUIRE(opened);
        db = std::move(opened).value();
        BOOST_REQUIRE(createSqliteSchema(*db));
        seed();
        reconnect();
    }
    ~BrowseFixture() {
        store.reset();
        db.reset();
        std::filesystem::remove_all(root);
    }
    void seed() {
        auto seed = bootstrapSeed();
        auto nodes = initialNodeAccounting(seed);
        BOOST_REQUIRE(nodes);
        bool active = false;
        SqliteMetadataTransaction tx(*db, active, bootstrapBudget);
        BOOST_REQUIRE(tx.begin());
        BOOST_REQUIRE(db->execute("INSERT INTO invite_key VALUES(1,randomblob(32))"));
        BOOST_REQUIRE(tx.users().insert({ { seed.adminUserId, seed.adminLogin, seed.adminDisplayName, UserRole::Administrator, true,
                                            AuthEpoch{}, Revision{}, seed.createdAt, seed.createdAt },
                                          std::move(seed.encodedPassword),
                                          PasswordVersion{} }));
        BOOST_REQUIRE(tx.settings().insertBootstrap({ seed.identity.instanceId, seed.identity.operationId, seed.createdAt, seed.maxUsers,
                                                      seed.quotas.privateSpace, seed.quotas.contribution, Revision{} }));
        BOOST_REQUIRE(tx.insertContentBinding(seed.identity.content));
        const QuotaSnapshot quota{ { seed.quotas.privateSpace, { ByteCount{}, NodeCount::from(1).value() }, { ByteCount{}, NodeCount{} } }, Revision{} };
        for (auto space : { Space{ seed.publicSpaceId, SpaceKind::Public, std::nullopt, seed.publicRootId }, Space{ seed.privateSpaceId, SpaceKind::Private, seed.adminUserId, seed.privateRootId } }) {
            BOOST_REQUIRE(tx.spaces().insert(space));
            BOOST_REQUIRE(tx.nodes().insertRoot({ space.rootNodeId, space.id, seed.adminUserId, seed.createdAt }));
            BOOST_REQUIRE(tx.quotas().insert(SpaceQuota{ space.id }, quota));
        }
        BOOST_REQUIRE(tx.quotas().insert(PublicContributionQuota{ seed.publicSpaceId, seed.adminUserId }, quota));
        BOOST_REQUIRE(tx.identityAudit().append({ seed.requestId, seed.createdAt, InstanceInitialized{ seed.adminUserId, seed.identity.instanceId } }));
        BOOST_REQUIRE(db->execute("INSERT INTO storage_accounting VALUES(1,1024,0,0,1)"));
        BOOST_REQUIRE(db->execute("INSERT INTO node_accounting VALUES(1," + std::to_string(nodes.value().used.value()) + ",0,1)"));
        BOOST_REQUIRE(tx.commit());
    }
    void reconnect() {
        store.reset();
        auto opened = SqliteConnection::open(root / "db");
        BOOST_REQUIRE(opened);
        store = std::make_unique<detail::MetadataStoreImpl>(std::move(opened).value(), bootstrapBudget);
    }
    std::unique_ptr<BrowseTransaction> write() {
        auto tx = store->beginBrowseWrite();
        BOOST_REQUIRE(tx);
        return std::move(tx).value();
    }
    std::unique_ptr<BrowseReadSnapshot> read() {
        auto snap = store->beginBrowseRead();
        BOOST_REQUIRE(snap);
        return std::move(snap).value();
    }
    void sql(const std::string& text) { BOOST_REQUIRE(db->execute(text)); }
    std::int64_t scalar(const std::string& text) {
        auto q = SqliteStatement::prepare(*db, text);
        BOOST_REQUIRE(q);
        auto row = q.value()->step();
        BOOST_REQUIRE(row && row.value());
        auto value = q.value()->integer(0);
        BOOST_REQUIRE(value);
        return value.value();
    }
};
template <class T>
T browseId(unsigned n) {
    char text[37];
    snprintf(text, sizeof(text), "00000000-0000-4000-8000-%012x", n);
    return T::parse(text).value();
}
inline UtcTime browseTime(std::int64_t n) { return UtcTime{ std::chrono::microseconds{ n } }; }
inline Principal browseActor() { return { bootstrapId<UserId>(2), UserRole::Administrator, {} }; }
}  // namespace anof::infrastructure::sqlite::testing
