// 解析上传控制命令、追加数据的定界头及实例预算条件。

#pragma once
#include <anof/application/transfer/TransferCommands.h>
#include <anof/transport/http/IdentityRequest.h>
namespace anof::http {
/// 将路径中的上传标识解析为 UploadId，只接受规范小写形式。
Parsed<UploadId> parseUploadId(std::string_view);
/// 校验登记键、目标、原文长度与可选摘要，重放和重名由应用决定。
Parsed<CreateUploadCommand> parseCreateUpload(std::string_view);
/// 构造上传完成命令。空对象沿用原目标，改投时须同时指定父节点和名称。
Parsed<CompleteUploadCommand> parseCompleteUpload(std::string_view, UploadId);
/// 从强标签保留实例和预算版本供授权后比较。
Parsed<StorageCondition> parseStorageCondition(const muduox::net::HttpHeaders&);
/// 根据条件与完整预算值构造更新命令。
Parsed<SetStorageBudgetCommand> parseStorageUpdate(std::string_view, StorageCondition);
/// 从固定长度 PATCH 请求头构造追加准备命令，实际确认偏移在异步打开时取得。
Parsed<PreparePatchCommand> parsePatchHeaders(const muduox::net::HttpHeaders&, UploadId);
}  // namespace anof::http
