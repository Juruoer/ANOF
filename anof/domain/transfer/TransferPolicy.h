// 声明上传登记、状态迁移、超时与历史清理的判定规则。

#pragma once
#include <anof/domain/transfer/Upload.h>

namespace anof {
/// 新增记录前分别检查活动任务和全部保留记录的限制。
Result<void> requireUploadCapacity(const UploadCounts&, const UploadCapacityLimits&);

/// 核对上传记录内持久化的期限与进度时刻。
Result<void> validateUploadDeadlines(const Upload&);

/// 判断任务是否已结束，终态仍可能有待清理文件。
bool isTerminal(UploadState) noexcept;

/// 只判断状态对是否可能出现。允许保持同一状态，仍须检查代次、偏移和其他字段的变化。
bool mayTransition(UploadState from, UploadState to) noexcept;

/// 两参数形式采用默认期限。已有任务须用 UploadSettings.h 中带持久期限的重载，不能套用当前配置。
Result<UtcTime> uploadExpiry(UtcTime created, UtcTime lastProgress);

/// 核对单份上传快照内部状态，不判断前后两次写入是否合法。
Result<void> validateUpload(const Upload&);

/// 持久化不变量检查，不替代事务内授权、独占资格和业务状态机。
Result<void> validateUploadReplacement(const Upload& before, const Upload& after);

/// 仅在终态记录保留期已过且清理完成后允许遗忘。
bool mayForgetUpload(const Upload&, UtcTime now) noexcept;
}  // namespace anof
