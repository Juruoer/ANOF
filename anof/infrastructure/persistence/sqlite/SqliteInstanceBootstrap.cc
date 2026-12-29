#include <anof/infrastructure/persistence/sqlite/SqliteBootstrapInternal.h>
#include <anof/infrastructure/persistence/sqlite/SqliteIdentitySql.h>
#include <anof/infrastructure/persistence/sqlite/SqliteInitializedState.h>
#include <anof/infrastructure/persistence/sqlite/SqliteInstanceBootstrap.h>
#include <anof/infrastructure/persistence/sqlite/SqliteInstanceFiles.h>
#include <anof/infrastructure/persistence/sqlite/SqliteMetadataTransaction.h>
#include <anof/infrastructure/persistence/sqlite/SqliteSchema.h>
#include <anof/infrastructure/persistence/sqlite/internal/InviteEvidence.h>
#include <anof/infrastructure/persistence/sqlite/internal/ShareEvidence.h>
#include <anof/infrastructure/system/internal/ShareKeys.h>

#include <new>

namespace anof::infrastructure::sqlite {
namespace {

/// 在初始化租约下写入实例的初始元数据，或复核上次引导是否已完成。
/// 引导写入与审计共享事务。构造时只保存选项和同步测试钩子，不访问实例。
class SqliteInstanceBootstrap final : public InstanceBootstrap {
public:
    SqliteInstanceBootstrap(SqliteBootstrapOptions options, detail::BootstrapHook hook) : options_(options), hook_(hook) {}
    /// 独占建库后统一写入初始状态，提交效果未知时须另行核验。
    InitResult<InitReceipt> createCurrent(const InstanceLease& lease, const TransferBootstrapSeed& input) override {
        const auto& seed = input.identity;
        auto stage = InitStage::Validate;
        try {
            if (!validateBootstrapSeed(seed)) return InitFailure{ InitError::InvalidInput, stage };
            auto password = EncodedPasswordHash::parse(seed.encodedPassword.view(), options_.passwordHashLimits);
            if (!password) return InitFailure{ InitError::InvalidInput, stage };
            auto files = detail::verifyInitializationFiles(lease, seed.identity, true);
            if (!files) return files.error();
            auto keys = system::makeLinuxInviteKeyStore();
            if (!keys) return detail::maintenanceFailure(keys.error().code, stage);
            auto protection = keys.value()->load(lease, seed.identity.instanceId);
            if (!protection) return detail::maintenanceFailure(protection.error().code, stage);
            ShareKeyId shareId{};
            {
                auto shareKeys = system::makeLinuxShareKeyStore();
                if (!shareKeys) return detail::maintenanceFailure(shareKeys.error().code, stage);
                auto key = shareKeys.value()->load(lease, seed.identity.instanceId);
                if (!key) return detail::maintenanceFailure(key.error().code, stage);
                shareId = key.value()->keyId();
            }
            stage = InitStage::CreateDatabase;
            auto database = detail::openInstanceDatabase(lease, options_.connection, true);
            if (!database) return database.error();
            stage = InitStage::Bootstrap;
            {
                bool active = false;
                SqliteMetadataTransaction tx(*database.value()->connection, active, options_.passwordHashLimits);
                if (auto begun = tx.begin(); !begun) return detail::maintenanceFailure(begun.error().code, stage);
                if (hook_) {
                    auto result = hook_(*database.value()->connection, detail::BootstrapPoint::Begun);
                    if (!result) return detail::maintenanceFailure(result.error().code, stage);
                }
                {
                    auto binding = detail::bindShareKey(*database.value()->connection, shareId);
                    if (!binding) return detail::maintenanceFailure(binding.error().code, stage);
                }
                auto boundKey = detail::bindInviteKey(*database.value()->connection, protection.value()->keyId());
                if (!boundKey) return detail::maintenanceFailure(boundKey.error().code, stage);
                const NewUser admin{ { seed.adminUserId, seed.adminLogin, seed.adminDisplayName, UserRole::Administrator,
                                       true, AuthEpoch{}, Revision{}, seed.createdAt, seed.createdAt },
                                     std::move(password).value(),
                                     PasswordVersion{} };
                if (auto inserted = tx.users().insert(admin); !inserted) return detail::maintenanceFailure(inserted.error().code, stage);
                if (auto inserted = tx.settings().insertBootstrap({ seed.identity.instanceId, seed.identity.operationId,
                                                                    seed.createdAt, seed.maxUsers, seed.quotas.privateSpace,
                                                                    seed.quotas.contribution, Revision{} });
                    !inserted)
                    return detail::maintenanceFailure(inserted.error().code, stage);
                {
                    auto inserted = tx.insertContentBinding(seed.identity.content);
                    if (!inserted) return detail::maintenanceFailure(inserted.error().code, stage);
                }
                for (const auto& space : { Space{ seed.publicSpaceId, SpaceKind::Public, std::nullopt, seed.publicRootId },
                                           Space{ seed.privateSpaceId, SpaceKind::Private, seed.adminUserId, seed.privateRootId } }) {
                    if (auto inserted = tx.spaces().insert(space); !inserted) return detail::maintenanceFailure(inserted.error().code, stage);
                    if (auto inserted =
                            tx.nodes().insertRoot({ space.rootNodeId, space.id, seed.adminUserId, seed.createdAt });
                        !inserted)
                        return detail::maintenanceFailure(inserted.error().code, stage);
                    const auto limit = space.kind == SpaceKind::Public ? seed.quotas.publicSpace : seed.quotas.privateSpace;
                    const QuotaSnapshot quota{
                        { limit, { ByteCount{}, NodeCount::from(1).value() }, { ByteCount{}, NodeCount{} } },
                        Revision{}
                    };
                    if (auto inserted = tx.quotas().insert(SpaceQuota{ space.id }, quota); !inserted)
                        return detail::maintenanceFailure(inserted.error().code, stage);
                }
                const QuotaSnapshot contribution{
                    { seed.quotas.contribution, { ByteCount{}, NodeCount::from(1).value() }, { ByteCount{}, NodeCount{} } },
                    Revision{}
                };
                if (auto inserted =
                        tx.quotas().insert(PublicContributionQuota{ seed.publicSpaceId, seed.adminUserId }, contribution);
                    !inserted)
                    return detail::maintenanceFailure(inserted.error().code, stage);
                {
                    auto statement = SqliteStatement::prepare(*database.value()->connection,
                                                              "INSERT INTO storage_accounting VALUES(1,?1,0,0,1)");
                    if (!statement) return detail::maintenanceFailure(statement.error().code, stage);
                    if (auto bound = statement.value()->bindInt64(1, input.contentBudget.value()); !bound)
                        return detail::maintenanceFailure(bound.error().code, stage);
                    if (auto inserted = statement.value()->step(); !inserted)
                        return detail::maintenanceFailure(inserted.error().code, stage);
                }
                {
                    auto counts = initialNodeAccounting(seed);
                    if (!counts) return detail::maintenanceFailure(counts.error().code, stage);
                    auto statement = SqliteStatement::prepare(*database.value()->connection, "INSERT INTO node_accounting VALUES(1,?1,?2,?3)");
                    if (!statement) return detail::maintenanceFailure(statement.error().code, stage);
                    const auto& n = counts.value();
                    for (auto bound : { statement.value()->bindInt64(1, n.used.value()),
                                        statement.value()->bindInt64(2, n.reserved.value()),
                                        statement.value()->bindInt64(3, n.revision.value()) })
                        if (!bound) return detail::maintenanceFailure(bound.error().code, stage);
                    if (auto inserted = statement.value()->step(); !inserted) return detail::maintenanceFailure(inserted.error().code, stage);
                }
                if (hook_) {
                    auto result = hook_(*database.value()->connection, detail::BootstrapPoint::BeforeAudit);
                    if (!result) return detail::maintenanceFailure(result.error().code, stage);
                }
                if (auto inserted =
                        tx.identityAudit().append({ seed.requestId, seed.createdAt,
                                                    InstanceInitialized{ seed.adminUserId, seed.identity.instanceId } });
                    !inserted)
                    return detail::maintenanceFailure(inserted.error().code, stage);
                if (hook_) {
                    auto result = hook_(*database.value()->connection, detail::BootstrapPoint::BeforeCommit);
                    if (!result) return detail::maintenanceFailure(result.error().code, stage);
                }
                if (auto committed = tx.commit(); !committed) return detail::maintenanceFailure(committed.error().code, stage);
            }
            // 引导写事务已经提交。这里失败仍可能有完整数据库，续作应复核原操作身份，不能重新插入管理员。
            stage = InitStage::Verify;
            auto checked = detail::verifyInitialized(*database.value()->connection, options_.passwordHashLimits, true);
            if (!checked) return detail::maintenanceFailure(checked.error().code, stage);
            if (!detail::verifyInvites(*database.value()->connection, *protection.value()) || !detail::verifyShareFile(*database.value()->connection, lease, protection.value()->instance(), options_.passwordHashLimits))
                return InitFailure{ InitError::IntegrityError, stage };
            if (auto closed = database.value()->close(lease, true, stage); !closed) return closed.error();
            return checked.value();
        } catch (const std::bad_alloc&) {
            return InitFailure{ InitError::InternalError, stage };
        } catch (const std::filesystem::filesystem_error&) {
            return InitFailure{ InitError::IoError, stage };
        }
    }
    /// 仅检查已保存的完整初始状态，不重新创建缺失行。
    InitResult<InitReceipt> verifyComplete(const InstanceLease& lease, const InitializationIdentity& identity) override {
        constexpr auto stage = InitStage::Verify;
        try {
            if (auto files = detail::verifyInitializationFiles(lease, identity, false); !files) return files.error();
            auto keys = system::makeLinuxInviteKeyStore();
            if (!keys) return detail::maintenanceFailure(keys.error().code, stage);
            auto protection = keys.value()->load(lease, identity.instanceId);
            if (!protection) return detail::maintenanceFailure(protection.error().code, stage);
            auto database = detail::openInstanceDatabase(lease, options_.connection, false);
            if (!database) return database.error();
            auto checked = detail::verifyInitialized(*database.value()->connection, options_.passwordHashLimits, true);
            if (!checked) return detail::maintenanceFailure(checked.error().code, stage);
            if (!(checked.value().identity.content == identity.content) ||
                checked.value().identity.instanceId != identity.instanceId ||
                checked.value().identity.operationId != identity.operationId)
                return InitFailure{ InitError::IntegrityError, stage };
            if (!detail::verifyInvites(*database.value()->connection, *protection.value()) || !detail::verifyShareFile(*database.value()->connection, lease, protection.value()->instance(), options_.passwordHashLimits))
                return InitFailure{ InitError::IntegrityError, stage };
            if (auto closed = database.value()->close(lease, true, stage); !closed) return closed.error();
            return checked.value();
        } catch (const std::bad_alloc&) {
            return InitFailure{ InitError::InternalError, stage };
        } catch (const std::filesystem::filesystem_error&) {
            return InitFailure{ InitError::IoError, stage };
        }
    }

private:
    SqliteBootstrapOptions options_;
    detail::BootstrapHook hook_;
};
}  // namespace
InitResult<std::unique_ptr<InstanceBootstrap>> detail::makeSqliteInstanceBootstrapWith(
    const SqliteBootstrapOptions& options, BootstrapHook hook) {
    if (!validPasswordLimits(options.passwordHashLimits) || options.connection.busyTimeoutMs < 0 || options.connection.busyTimeoutMs > 5000)
        return InitFailure{ InitError::InvalidInput, InitStage::Validate };
    try {
        return std::unique_ptr<InstanceBootstrap>(new SqliteInstanceBootstrap(options, hook));
    } catch (const std::bad_alloc&) {
        return InitFailure{ InitError::InternalError, InitStage::Validate };
    }
}
InitResult<std::unique_ptr<InstanceBootstrap>> makeSqliteContentBootstrap(const SqliteBootstrapOptions& options) {
    return detail::makeSqliteInstanceBootstrapWith(options, nullptr);
}
InitResult<std::unique_ptr<InstanceBootstrap>> makeSqliteInstanceBootstrap(const SqliteBootstrapOptions& options) {
    return detail::makeSqliteInstanceBootstrapWith(options, nullptr);
}
}  // namespace anof::infrastructure::sqlite
