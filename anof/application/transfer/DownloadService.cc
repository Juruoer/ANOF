#include <anof/application/ports/DriveMetadataStore.h>
#include <anof/application/transfer/DownloadService.h>
#include <anof/application/transfer/PolicyService.h>
#include <anof/domain/drive/DirectoryPolicy.h>
namespace anof {
namespace {
/// 两种授权在进入这里前各自检查访问范围，内容核对和用户策略始终共用本快照。
Result<DownloadGrant> contentGrant(TransferReadSnapshot& read, const NodeDetails& node, NodeId id, std::optional<UserId> user, const TransferPolicySettings& cfg, const SharingSettings* anonymous) {
    if (!std::holds_alternative<FileContentMetadata>(node.content)) return ErrorCode::NotAFile;
    auto blob = read.blobs().findByNode(id);
    if (!blob) return blob.error();
    if (!blob.value()) return ErrorCode::IntegrityError;
    auto* drive = dynamic_cast<DriveReadSnapshot*>(&read);
    if (!drive) return ErrorCode::InternalError;
    auto record = drive->blobLifecycle().record(blob.value()->id);
    if (!record) return record.error();
    if (!record.value()) return ErrorCode::IntegrityError;
    if (record.value()->state == BlobState::Unavailable) return ErrorCode::IntegrityError;
    if (record.value()->state != BlobState::Available) return ErrorCode::Retryable;
    const auto& content = std::get<FileContentMetadata>(node.content);
    if (content.size.value() != blob.value()->size.value() || content.sha256 != blob.value()->sha256.bytes())
        return ErrorCode::IntegrityError;
    TransferAdmissionPolicy policy;
    if (user) {
        auto* policies = dynamic_cast<TransferPolicyReader*>(&read);
        if (!policies) return ErrorCode::InternalError;
        auto loaded = readAdmission(*policies, *user, cfg);
        if (!loaded) return loaded.error();
        policy = loaded.value();
    } else {
        if (!anonymous) return ErrorCode::InternalError;
        policy.downloads = anonymous->maxConcurrentAnonymousDownloads;
        policy.rates.download = TransferRate::from(anonymous->maxAnonymousDownloadRateKibS.value()).value();
    }
    return DownloadGrant{ user, { id, node.metadata.name, *blob.value() }, policy };
}
}  // namespace
Result<DownloadGrant> prepareDownload(TransferMetadataStore& store, Clock& clock, const RequestContext& context, NodeId id, const TransferPolicySettings& cfg) {
    auto opened = store.beginTransferRead();
    if (!opened) return opened.error();
    auto& read = *opened.value();
    auto actor = read.authorization().requireActiveSession(context.credential, clock.now());
    if (!actor) return actor.error();
    auto node = read.nodes().find(id);
    if (!node) return node.error();
    if (!node.value()) return ErrorCode::NotFound;
    auto space = read.spaces().find(node.value()->metadata.spaceId);
    if (!space) return space.error();
    if (!space.value()) return ErrorCode::IntegrityError;
    auto allowed = requireCreatePermission(actor.value(), *space.value());
    if (!allowed) return allowed.error();
    const bool directory = std::holds_alternative<DirectoryContent>(node.value()->content);
    auto parent = directory ? std::optional<NodeId>{ id } : node.value()->metadata.parentId;
    if (!parent) return ErrorCode::IntegrityError;
    auto path = read.nodes().findActiveDirectoryPath(space.value()->id, *parent);
    if (!path) return path.error();
    if (path.value().empty() || path.value().front().id != space.value()->rootNodeId || path.value().back().id != *parent)
        return ErrorCode::IntegrityError;
    if (directory) return ErrorCode::NotAFile;
    return contentGrant(read, *node.value(), id, actor.value().userId, cfg, nullptr);
}
Result<DownloadGrant> prepareSharedDownload(TransferMetadataStore& store, Clock& clock, VisitorService& visitors, const VisitorContext& ctx, const OpenSharedDownload& cmd, const TransferPolicySettings& cfg, const SharingSettings& settings) {
    auto opened = store.beginTransferRead();
    if (!opened) return opened.error();
    auto& read = *opened.value();
    const auto now = clock.now();
    auto viewer = visitors.authenticate(read, ctx, cmd.access, now);
    if (!viewer) return viewer.error();
    auto scoped = dynamic_cast<ShareReader&>(read).resolve(cmd.access.id, cmd.node, now);
    if (!scoped) return scoped.error();
    auto node = read.nodes().find(cmd.node);
    if (!node) return node.error();
    if (!node.value()) return ErrorCode::NotFound;
    return contentGrant(read, *node.value(), cmd.node, viewer.value().user, cfg, &settings);
}
}  // namespace anof
