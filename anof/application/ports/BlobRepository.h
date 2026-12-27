// 查询内容与节点、上传之间的引用关系，登记发布后的不可变对象。

#pragma once
#include <anof/core/Page.h>
#include <anof/domain/drive/Blob.h>

#include <optional>

namespace anof {
/// 按对象或节点定位内容并检查仍然有效的引用。
class BlobReader {
public:
    virtual ~BlobReader() = default;

    /// 按对象标识读取内容描述，未找到时返回空值。
    virtual Result<std::optional<Blob>> find(BlobId) = 0;

    /// 沿文件节点的引用定位内容，目录没有可下载对象。
    virtual Result<std::optional<Blob>> findByNode(NodeId) = 0;

    /// READY/COMMITTING 仅表示固定候选ID，尚无 Blob 行也须可查询。
    virtual Result<std::optional<BlobId>> candidateForUpload(UploadId) = 0;

    /// 检查是否仍有节点引用，回收时还需检查上传引用。
    virtual Result<bool> hasNodeReference(BlobId) = 0;

    /// 核对未结束的上传关联，避免回收正在发布的对象。
    virtual Result<bool> hasUploadReference(BlobId) = 0;

    /// 按对象标识分页读取，续页从上次结束位置之后开始。
    virtual Result<Page<Blob, BlobId>> list(PageSize, std::optional<BlobId>) = 0;
};

/// 在传输事务中维护不可变对象与文件节点的关联。
class BlobRepository : public BlobReader {
public:
    /// 唯一ID插入有引用的AVAILABLE记录，真实事件时间不可省略；同事务创建Node并转换计量。
    /// 不允许覆盖描述、无引用初始记录或任意删除。
    virtual Result<void> insert(const BlobRecord&) = 0;
};
}  // namespace anof
