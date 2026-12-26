#pragma once
#include <anof/application/ports/ContentPatchCleanup.h>
#include <anof/domain/transfer/TransferPolicySettings.h>
#include <anof/application/ports/NodeIdGenerator.h>
#include <anof/application/ports/TransferIdGenerator.h>
#include <anof/application/ports/TransferMetadataStore.h>
#include <anof/application/transfer/TransferCommands.h>

namespace anof {
struct UploadCreation {
    Upload upload;
    bool inserted;
};
struct UploadPatch {
    Upload upload;
    UploadOffset end;
    TransferAdmissionPolicy policy{};
    std::optional<ContentPatch> synced{};
};
// 每次调用只持有短 metadata 事务，不做磁盘、哈希或等待。跨阶段必须匹配 generation。
class UploadService {
public:
    UploadService(TransferMetadataStore& store, Clock& clock, TransferIdGenerator& ids, NodeIdGenerator& nodes,
                  ContentIdGenerator& contents, TransferPolicySettings settings = {}, UploadSettings uploads = {})
        : store_(store), clock_(clock), ids_(ids), nodes_(nodes), settings_(settings), uploads_(uploads), contents_(contents) {}
    Result<std::optional<Upload>> findReplay(const RequestContext&, const CreateUploadCommand&);
    Result<UploadCreation> create(const RequestContext&, const CreateUploadCommand&, ByteCount free, ByteCount margin);
    Result<UploadView> get(const RequestContext&, UploadId);
    Result<Upload> read(UploadId);  // 内部权威重读；不直接暴露给 HTTP。
    // 同一授权快照重读上传及展示字段，不刷新生命周期；写后调用失败由runtime保留未知结果语义。
    Result<UploadView> view(const RequestContext&, UploadId);
    Result<Upload> refresh(const RequestContext&, UploadId);
    Result<Upload> opened(UploadId, UploadGeneration);
    Result<UploadPatch> preparePatch(const RequestContext&, const PreparePatchCommand&);
    Result<Upload> commitPatch(const RequestContext&, const UploadPatch&,
                               std::optional<CommittedContentPatch>& receipt);
    Result<Upload> acceptComplete(const RequestContext&, const CompleteUploadCommand&);
    Result<Upload> recordVerification(UploadId, UploadGeneration, Sha256, RequestId);
    Result<Upload> preparePublish(UploadId, UploadGeneration);
    Result<Upload> commitPublish(UploadId, UploadGeneration, RequestId);
    Result<Upload> markObject(UploadId, UploadGeneration);
    Result<Upload> publicationConflict(UploadId, UploadGeneration, TransferFailure);
    Result<Upload> cancel(const RequestContext&, UploadId);
    Result<Upload> terminate(UploadId, UploadGeneration, UploadState, TransferFailure, RequestId);
    Result<Upload> confirmCleanup(UploadId, UploadGeneration);
    Result<StorageView> storage(const RequestContext&);
    Result<StorageView> setBudget(const RequestContext&, const SetStorageBudgetCommand&);

private:
    TransferMetadataStore& store_;
    Clock& clock_;
    TransferIdGenerator& ids_;
    NodeIdGenerator& nodes_;
    TransferPolicySettings settings_;
    UploadSettings uploads_;
    ContentIdGenerator& contents_;
    Result<UploadCreation> registerUpload(const RequestContext&, const CreateUploadCommand&, ByteCount, ByteCount, bool);
};
}  // namespace anof
