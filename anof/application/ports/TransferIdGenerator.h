// 为上传任务和候选内容对象分别分配标识。

#pragma once
#include <anof/core/Id.h>
namespace anof {
/// 分别为上传任务和发布对象分配标识。
class TransferIdGenerator {
public:
    virtual ~TransferIdGenerator() = default;
    virtual Result<UploadId> uploadId() = 0;
    virtual Result<BlobId> blobId() = 0;
};
}  // namespace anof
