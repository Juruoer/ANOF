// 提供在指定空间和父目录下创建目录的用例入口。

#pragma once

#include <anof/application/RequestContext.h>
#include <anof/application/ports/MetadataStore.h>
#include <anof/application/ports/NodeIdGenerator.h>

namespace anof {

/// 在给定父目录下创建一个子目录。
struct CreateDirectoryCommand {
    SpaceId spaceId;
    NodeId parentId;
    std::string name;
};

/// 同时返回新目录快照和写入后的父目录版本。
struct CreateDirectoryResult {
    DirectorySnapshot directory;
    Revision parentRevision;
};

/// 记录一次创建目录尝试中分配的候选标识，便于排查提交结果。
/// 仅供可信调用方记录/核对失败；候选 ID 不代表提交成功，也不是幂等键。
struct CreateDirectoryAttempt {
    NodeId candidateNodeId;
    RequestId requestId;
};

/// 在指定父目录下创建子目录，将节点、用量和审计变更一起提交。
/// 仅在元数据线程同步调用，构造时借用的依赖须覆盖本对象的生命周期。
class CreateDirectory {
public:
    CreateDirectory(MetadataStore& metadata, Clock& clock, NodeIdGenerator& nodeIds)
        : metadata_(metadata), clock_(clock), nodeIds_(nodeIds) {}

    /// 在给定父目录下创建一个子目录。
    Result<CreateDirectoryResult> execute(const RequestContext& context, const CreateDirectoryCommand& command,
                                          std::optional<CreateDirectoryAttempt>* attempt = nullptr);

private:
    MetadataStore& metadata_;
    Clock& clock_;
    NodeIdGenerator& nodeIds_;
};

}  // namespace anof
