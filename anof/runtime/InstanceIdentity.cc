#include <anof/application/identity/InviteBinding.h>
#include <anof/application/ports/ShareMaintenance.h>
#include <anof/application/transfer/ContentTransfer.h>
#include <anof/infrastructure/crypto/SodiumContentKeyStore.h>
#include <anof/infrastructure/crypto/SodiumCredentialIssuer.h>
#include <anof/infrastructure/crypto/SodiumIdentityIdGenerator.h>
#include <anof/infrastructure/crypto/SodiumInviteTokenCodec.h>
#include <anof/infrastructure/crypto/SodiumNodeIdGenerator.h>
#include <anof/infrastructure/crypto/SodiumPasswordHasher.h>
#include <anof/infrastructure/crypto/SodiumTransferIdGenerator.h>
#include <anof/infrastructure/persistence/sqlite/SqliteAuditRetention.h>
#include <anof/infrastructure/persistence/sqlite/SqliteContent.h>
#include <anof/infrastructure/persistence/sqlite/SqliteMetadataStore.h>
#include <anof/infrastructure/storage/local/LocalContentFileStore.h>
#include <anof/infrastructure/storage/local/LocalTransferFileStore.h>
#include <anof/infrastructure/system/LinuxInviteKeyStore.h>
#include <anof/infrastructure/system/LinuxShareKeyStore.h>
#include <anof/infrastructure/system/SystemClock.h>
#include <anof/runtime/InstanceIdentity.h>
#include <anof/runtime/InstancePasswordPolicy.h>

namespace anof::runtime {
static Result<MetadataWorkerResources> resourcesFor(
    std::function<Result<std::unique_ptr<TransferMetadataStore>>()> reopen, std::unique_ptr<AuditRetention> retention);
Result<MetadataWorkerResources> makeInstanceMetadataResources(const std::filesystem::path& database) {
    auto reopen = [database]() -> Result<std::unique_ptr<TransferMetadataStore>> {
        auto store = infrastructure::sqlite::openSqliteDeletionListingStore(database, { instancePasswordPolicy().verification, {} });
        if (!store) return store.error();
        return std::unique_ptr<TransferMetadataStore>(std::move(store).value());
    };
    auto retention = infrastructure::sqlite::openSqliteAuditRetention(database);
    if (!retention) return retention.error();
    return resourcesFor(std::move(reopen), std::move(retention).value());
}
static Result<MetadataWorkerResources> resourcesFor(
    std::function<Result<std::unique_ptr<TransferMetadataStore>>()> reopen, std::unique_ptr<AuditRetention> retention) {
    if (!retention) return ErrorCode::InternalError;
    auto store = reopen();
    if (!store) return store.error();
    auto clock = infrastructure::system::makeSystemClock();
    if (!clock) return clock.error();
    auto nodes = infrastructure::crypto::makeSodiumNodeIdGenerator();
    if (!nodes) return nodes.error();
    auto ids = infrastructure::crypto::makeSodiumIdentityIdGenerator();
    if (!ids) return ids.error();
    auto issuer = infrastructure::crypto::makeSodiumCredentialIssuer();
    if (!issuer) return issuer.error();
    auto invites = infrastructure::crypto::makeSodiumInviteTokenCodec();
    if (!invites) return invites.error();
    auto transfers = infrastructure::crypto::makeSodiumTransferIdGenerator();
    if (!transfers) return transfers.error();
    auto driveIds = infrastructure::crypto::makeSodiumDriveIdGenerator();
    if (!driveIds) return driveIds.error();
    auto contentIds = infrastructure::crypto::makeSodiumContentIdGenerator();
    if (!contentIds) return contentIds.error();
    MetadataWorkerResources resources{ std::move(store).value(), std::move(clock).value(), std::move(nodes).value(),
                                       std::make_unique<IdentityMetadataResources>(IdentityMetadataResources{
                                           std::move(ids).value(), std::move(issuer).value(), std::move(invites).value() }),
                                       std::move(transfers).value(), std::move(reopen), std::move(driveIds).value(), std::move(retention) };
    resources.contentIds = std::move(contentIds).value();
    return resources;
}

Result<void> bindInstanceShares(MetadataWorkerResources& resources, const InstanceLease& lease, SharingSettings settings) {
    if (!resources.identity || !resources.metadata || !settings.valid()) return ErrorCode::InvalidArgument;
    auto read = resources.metadata->beginRead();
    if (!read) return read.error();
    auto* shares = dynamic_cast<ShareReader*>(read.value().get());
    if (!shares) return ErrorCode::InternalError;
    auto instance = read.value()->settings().get();
    if (!instance) return instance.error();
    if (!instance.value()) return ErrorCode::IntegrityError;
    auto id = shares->shareKeyId();
    if (!id) return id.error();
    ShareBinding binding{ instance.value()->instanceId, id.value() };
    // 先结束数据库快照，再打开持锁目录中的正式密钥。任一项缺失都不能重新生成。
    read.value().reset();
    auto keys = infrastructure::system::makeLinuxShareKeyStore();
    if (!keys) return keys.error();
    auto key = keys.value()->load(lease, binding.instance);
    if (!key) return key.error();
    if (!key.value() || !binding.matches(*key.value())) return ErrorCode::IntegrityError;
    resources.identity->shares = std::move(key).value();
    resources.identity->sharing = settings;
    return {};
}

/// 按数据库绑定核对实例邀请密钥，空邀请表也不能跳过。
static Result<MetadataWorkerResources> bindInvites(const InstanceLease& lease, Result<MetadataWorkerResources> resources) {
    if (!resources) return resources.error();
    auto read = resources.value().metadata->beginRead();
    if (!read) return read.error();
    if (!read.value()) return ErrorCode::InternalError;
    auto binding = readInviteBinding(*read.value());
    if (!binding) return binding.error();
    // 绑定已复制到本地，读取密钥文件时无需继续占用数据库快照。
    read.value().reset();

    auto keys = infrastructure::system::makeLinuxInviteKeyStore();
    if (!keys) return keys.error();
    auto key = keys.value()->load(lease, binding.value().instance);
    if (!key) return key.error();
    if (!key.value() || !binding.value().matches(*key.value())) return ErrorCode::IntegrityError;
    resources.value().identity->protection = std::move(key).value();
    return std::move(resources).value();
}

Result<MetadataWorkerResources> makeInstanceMetadataResources(const InstanceLease& lease) {
    return bindInvites(lease, makeInstanceMetadataResources(lease.root() / ".anof" / "metadata.sqlite3"));
}
Result<MetadataWorkerResources> makeInstanceMetadataResources(
    const InstanceLease& lease, const ContentProtection& keys) {
    auto retention = infrastructure::sqlite::openSqliteAuditRetention(lease, keys);
    if (!retention) return retention.error();
    auto reopen = [&lease, &keys]() -> Result<std::unique_ptr<TransferMetadataStore>> {
        auto store = infrastructure::sqlite::openSqliteContentStore(lease, keys, { instancePasswordPolicy().verification, {} });
        if (!store) return store.error();
        return std::unique_ptr<TransferMetadataStore>(std::move(store).value());
    };
    return bindInvites(lease, resourcesFor(std::move(reopen), std::move(retention).value()));
}

Result<std::unique_ptr<TransferFileStore>> makeInstanceTransferFiles(const InstanceLease& lease, const ContentProtection& keys) {
    auto factory = infrastructure::storage::makeLocalContentFileFactory();
    if (!factory) return factory.error();
    auto files = factory.value()->open(lease, keys);
    auto* store = std::get_if<std::unique_ptr<ContentFileStore>>(&files);
    if (!store || !*store) return ErrorCode::IntegrityError;
    auto index = infrastructure::sqlite::openSqliteContentIndex(lease, keys);
    if (!index) return index.error();
    auto utilities = infrastructure::storage::openLocalTransferUtilities(lease, keys);
    if (!utilities) return utilities.error();
    return std::unique_ptr<TransferFileStore>(new ContentTransfer(
        std::move(*store), std::move(index).value(), std::move(utilities).value()));
}

Result<PasswordWorkerResources> makeInstancePasswordResources() {
    auto hasher = infrastructure::crypto::makeSodiumPasswordHasher(instancePasswordPolicy());
    if (!hasher) return hasher.error();
    // 此值仅用于不存在账户的等成本验证，不创建账户、不生成凭证。每次启动生成新盐。
    auto input = PasswordInput::parse("ANOF-dummy-verification-input");
    if (!input) return input.error();
    auto dummy = hasher.value()->hash(input.value());
    if (!dummy) return dummy.error();
    return PasswordWorkerResources{ std::move(hasher).value(), std::move(dummy).value() };
}
}  // namespace anof::runtime
