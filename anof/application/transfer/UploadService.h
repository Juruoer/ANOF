// 提供上传登记、续写、校验、发布与清理各阶段的元数据操作。

#pragma once
#include <anof/application/ports/ContentPatchCleanup.h>
#include <anof/application/ports/NodeIdGenerator.h>
#include <anof/application/ports/TransferIdGenerator.h>
#include <anof/application/ports/TransferMetadataStore.h>
#include <anof/application/transfer/TransferCommands.h>
#include <anof/domain/transfer/TransferPolicySettings.h>

namespace anof {
/// 管理员鉴权后在现有传输快照读取账目，不采集文件系统信息。
Result<StorageView> readStorage(TransferReadSnapshot&, InstanceId);

/// 区分本次新增与幂等命中，避免重复创建临时文件。
struct UploadCreation {
    Upload upload;
    bool inserted;
};

/// 准备阶段保留原始代次和偏移。文件线程同步后才填入 synced，不能用请求长度代替同步结果。
struct UploadPatch {
    Upload upload;
    UploadOffset end;
    TransferAdmissionPolicy policy{};
    std::optional<ContentPatch> synced{};
};

/// 负责上传登记、分段进度确认、文件提交和终态清理所需的元数据操作。
/// 每次调用只持有短事务，不做磁盘读写、哈希计算或等待。跨阶段用 generation 核对结果，避免迟到的任务覆盖新进度。
class UploadService {
public:
    UploadService(TransferMetadataStore& store, Clock& clock, TransferIdGenerator& ids, NodeIdGenerator& nodes,
                  ContentIdGenerator& contents, TransferPolicySettings settings = {}, UploadSettings uploads = {})
        : store_(store), clock_(clock), ids_(ids), nodes_(nodes), settings_(settings), uploads_(uploads), contents_(contents) {}

    /// 原始参数相同才算重放，命中后会刷新任务生命周期。未命中并不保证随后登记一定成功。
    Result<std::optional<Upload>> findReplay(const RequestContext&, const CreateUploadCommand&);

    /// free 和 margin 是容量采样与安全余量。仅 inserted 为真时才为新任务创建暂存文件。
    Result<UploadCreation> create(const RequestContext&, const CreateUploadCommand&, ByteCount free, ByteCount margin);

    /// 返回请求者可见的上传状态，按任务标识查找。
    Result<UploadView> get(const RequestContext&, UploadId);

    /// 供内部恢复读取持久快照，不能直接向请求者返回。
    Result<Upload> read(UploadId);  // 内部权威重读；不直接暴露给 HTTP。

    /// 同一授权快照重读上传及展示字段，不刷新生命周期；写后调用失败由runtime保留未知结果语义。
    Result<UploadView> view(const RequestContext&, UploadId);

    /// 重新核对请求身份并读取最新任务，供跨阶段操作继续。
    Result<Upload> refresh(const RequestContext&, UploadId);

    /// 临时文件创建后按代次确认上传可继续。
    Result<Upload> opened(UploadId, UploadGeneration);

    /// 检查当前会话和可追加范围。返回后不保留事务，写盘期间上传仍可能被取消。
    Result<UploadPatch> preparePatch(const RequestContext&, const PreparePatchCommand&);

    /// 提交前重新授权并校验同步结果。每次调用先清空 receipt，只有明确提交成功才交付清理凭据。
    /// 结果未知时须重新读取持久状态，不能推断旧尾槽已失效。
    Result<Upload> commitPatch(const RequestContext&, const UploadPatch&,
                               std::optional<CommittedContentPatch>& receipt);

    /// 接纳完整上传的发布请求，后续校验和节点创建仍可能失败。
    Result<Upload> acceptComplete(const RequestContext&, const CompleteUploadCommand&);

    /// 按原代次记录全文校验结果，避免迟到的结果覆盖新任务。
    Result<Upload> recordVerification(UploadId, UploadGeneration, Sha256, RequestId);

    /// 先持久化发布意图并固定候选对象，再由磁盘线程发布文件。文件位置不能单独证明节点已创建。
    Result<Upload> preparePublish(UploadId, UploadGeneration);

    /// 提交文件节点、内容归属和相关账目，结果未知时先查明事实再恢复。
    Result<Upload> commitPublish(UploadId, UploadGeneration, RequestId);

    /// 记录文件已位于对象区，节点是否可见仍以发布事务为准。
    Result<Upload> markObject(UploadId, UploadGeneration);

    /// 记录发布冲突原因，使调用方能据当前状态决定下一步。
    Result<Upload> publicationConflict(UploadId, UploadGeneration, TransferFailure);

    /// 请求终止本人的上传，返回时磁盘文件可能仍待删除。
    Result<Upload> cancel(const RequestContext&, UploadId);

    /// 按预期代次结束任务，保留后续清理需要的信息。
    Result<Upload> terminate(UploadId, UploadGeneration, UploadState, TransferFailure, RequestId);

    /// 记录上传文件已清理，并结算相应的物理预留。
    /// 调用前须完成文件删除和目录同步，确认后才能释放对应的物理预留。
    Result<Upload> confirmCleanup(UploadId, UploadGeneration);

    /// 读取经授权的存储账目，磁盘采样由外层补充。
    Result<StorageView> storage(const RequestContext&);

    /// 核对实例及账本版本后调整预算。
    Result<StorageView> setBudget(const RequestContext&, const SetStorageBudgetCommand&);

private:
    TransferMetadataStore& store_;
    Clock& clock_;
    TransferIdGenerator& ids_;
    NodeIdGenerator& nodes_;
    TransferPolicySettings settings_;
    UploadSettings uploads_;
    ContentIdGenerator& contents_;

    /// 将查重、登记和资源预留合在一个事务中，避免并发重试重复扣账。
    Result<UploadCreation> registerUpload(const RequestContext&, const CreateUploadCommand&, ByteCount, ByteCount, bool);
};
}  // namespace anof
