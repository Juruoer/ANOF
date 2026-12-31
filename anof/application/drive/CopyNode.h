// 普通复制和分享保存的事务内写入步骤，来源和目标授权由各自用例完成。
#pragma once

#include <anof/application/drive/DriveCommands.h>
#include <anof/application/ports/DriveMetadataStore.h>
#include <anof/application/ports/NodeIdGenerator.h>

namespace anof {
/// 所有输入必须来自同一写事务。目录提供已授权的完整树，文件只提供版本条件。
/// 写入副本、计费、更新父版本和审计，不提交。生成的 ID 在提交成功后才可并入批次。
Result<NodeDetails> copyAuthorizedNode(DriveTransaction&, const RequestContext&, const Principal&,
                                       const CopyNodeCommand&, const Space&, const DirectoryPath&,
                                       std::optional<TreeSnapshot>, NodeIdGenerator&, Clock&, std::vector<NodeId>& created);
}  // namespace anof
