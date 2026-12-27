// 为明文上传场景创建测试任务并确认追加进度。

#pragma once
#include <anof/application/transfer/UploadService.h>

namespace anof::testing {
/// 元数据种子模拟已同步的明文 PATCH。磁盘及 HTTP 用例由真实写入器提供回执。
class PlainUploadFixture : public UploadService {
public:
    PlainUploadFixture(TransferMetadataStore& store, Clock& clock, TransferIdGenerator& ids, NodeIdGenerator& nodes,
                       ContentIdGenerator& contents, TransferPolicySettings policy = {}, UploadSettings uploads = {})
        : UploadService(store, clock, ids, nodes, contents, policy, uploads), store_(store) {}

    /// 在真实事务中确认测试分段，推进持久偏移。
    Result<Upload> commitPatch(const RequestContext& ctx, UploadPatch patch) {
        auto snapshot = store_.beginTransferRead();
        if (!snapshot) return snapshot.error();
        auto point = dynamic_cast<ContentReader&>(*snapshot.value()).checkpoint(patch.upload.id);
        if (!point) return point.error();
        snapshot.value().reset();
        if (point.value().content.format != ContentFormat::Plain) return ErrorCode::IntegrityError;
        patch.synced = ContentPatch{ patch.upload.generation, patch.upload.durableOffset, patch.end, TailSlot::None, { point.value().content.id, 0, {} } };
        std::optional<CommittedContentPatch> receipt;
        return UploadService::commitPatch(ctx, patch, receipt);
    }

private:
    TransferMetadataStore& store_;
};
}  // namespace anof::testing
