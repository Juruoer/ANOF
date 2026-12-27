#include <anof/application/maintenance/InitializeInstance.h>
#include <anof/infrastructure/config/TomlInstanceConfiguration.h>
#include <anof/infrastructure/crypto/SodiumContentKeyStore.h>
#include <anof/infrastructure/crypto/SodiumIdentityIdGenerator.h>
#include <anof/infrastructure/crypto/SodiumPasswordHasher.h>
#include <anof/infrastructure/crypto/SodiumRequestIdentity.h>
#include <anof/infrastructure/persistence/sqlite/SqliteContent.h>
#include <anof/infrastructure/persistence/sqlite/SqliteInstanceBootstrap.h>
#include <anof/infrastructure/persistence/sqlite/SqliteInstanceMaintenance.h>
#include <anof/infrastructure/system/LinuxInstanceInitializer.h>
#include <anof/infrastructure/system/LinuxInstanceLock.h>
#include <anof/infrastructure/system/SystemClock.h>
#include <anof/runtime/InstanceInitialization.h>
#include <anof/runtime/InstancePasswordPolicy.h>

namespace anof::runtime {
InitResult<InitReceipt> initializeInstance(TransferInitOptions options, PasswordInput password) {
    try {
        auto files = infrastructure::system::makeLinuxContentInitializer(options.instance.configuration);
        const infrastructure::sqlite::SqliteBootstrapOptions opts{ instancePasswordPolicy().verification, {} };
        auto database = infrastructure::sqlite::makeSqliteContentBootstrap(opts);
        auto keys = infrastructure::crypto::makeSodiumContentKeyStore();
        if (!keys) return InitFailure{ InitError::InternalError, InitStage::Validate };
        if (!files) return files.error();
        if (!database) return database.error();
        auto hasher = infrastructure::crypto::makeSodiumPasswordHasher(instancePasswordPolicy());
        auto ids = infrastructure::crypto::makeSodiumIdentityIdGenerator();
        auto requests = infrastructure::crypto::makeSodiumRequestIdentity();
        auto clock = infrastructure::system::makeSystemClock();
        if (!hasher || !ids || !requests || !clock) return InitFailure{ InitError::InternalError, InitStage::Validate };
        InitializeInstance useCase(*files.value(), *database.value(), *hasher.value(), *ids.value(), *clock.value(), *keys.value());
        return useCase.execute(std::move(options), std::move(password), requests.value()->forExchange(0, 1));
    } catch (...) {
        return InitFailure{ InitError::InternalError, InitStage::Validate };
    }
}
Result<PreparedInstance> prepareContentInstance(const std::filesystem::path& root) {
    try {
        auto locks = infrastructure::system::makeLinuxInstanceLockProvider();
        auto configuration = infrastructure::config::makeTomlContentConfigurationLoader();
        auto bindings = infrastructure::sqlite::makeSqliteContentBindingReader();
        auto keys = infrastructure::crypto::makeSodiumContentKeyStore();
        if (!locks || !configuration || !bindings || !keys) return ErrorCode::InternalError;
        // 先取得独占锁，再读取配置和绑定，防止不同阶段看到来自两次维护的状态。
        auto lease = locks.value()->acquire(root);
        if (!lease) return lease.error();
        if (!lease.value()) return ErrorCode::IntegrityError;
        auto cfg = configuration.value()->load(*lease.value());
        if (!cfg) return cfg.error();
        if (!validateInstanceConfiguration(cfg.value())) return ErrorCode::InvalidArgument;
        auto protectedInstance = protectInstance(std::move(lease).value(), std::move(cfg).value(),
                                                 *bindings.value(), *keys.value());
        auto* instance = std::get_if<ProtectedInstance>(&protectedInstance);
        if (!instance) return ErrorCode::IntegrityError;
        auto maintenance = infrastructure::sqlite::makeSqliteInstanceMaintenance(
            *instance->protection, { instancePasswordPolicy().verification, {} });
        if (!maintenance) return maintenance.error();
        auto verified = maintenance.value()->verify(*instance->lease);
        if (!verified) return verified.error();
        maintenance.value().reset();
        return PreparedInstance{ std::move(instance->lease), std::move(instance->configuration),
                                 std::move(instance->protection) };
    } catch (...) {
        return ErrorCode::InternalError;
    }
}
InitResult<InitReceipt> finishInitialization(const std::filesystem::path& root) {
    try {
        auto files = infrastructure::system::makeLinuxContentInitializer();
        auto database = infrastructure::sqlite::makeSqliteContentBootstrap({ instancePasswordPolicy().verification, {} });
        if (!files) return files.error();
        if (!database) return database.error();
        return FinishInitialization(*files.value(), *database.value()).execute(root);
    } catch (...) {
        return InitFailure{ InitError::InternalError, InitStage::Validate };
    }
}
}  // namespace anof::runtime
