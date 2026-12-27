// 协调上传登记上限、历史清理与账户停用时的取消标记。

#pragma once

#include <anof/application/ports/UploadRepository.h>

namespace anof {
/// 区分本人活动任务与全部保留记录，用于解释登记余量。
struct UserUploadCounts {
    std::uint64_t active;
    std::uint64_t records;
};

/// 通过当前事务的上传读取或写入接口借用容量管理能力。
/// 活动任务与待清理记录分别保存 UploadPosition，独立推进扫描。
class UploadCapacityReader {
public:
    virtual ~UploadCapacityReader() = default;

    /// 按用户统计活动任务与全部保留记录，不包含实时连接数。
    virtual Result<UserUploadCounts> userCounts(UserId) = 0;
};

/// 按实例实际阈值检查并登记上传，避免检查和写入分离。
class UploadCapacityRepository : public UploadCapacityReader {
public:
    /// 检查活动数和记录容量后插入上传记录。
    /// 只用于新登记。失败时由调用者回滚同一事务内的预留。
    /// 跳过未启用的上限，按领域约定的优先级返回四种容量错误之一。
    virtual Result<void> insertWithLimits(const Upload&, const UploadCapacityLimits&) = 0;

    /// 按 (forgetAfter, id) 顺序最多清除 limit 条符合条件的记录，可限定账户。
    /// 调用者应先提交本次短事务，再重新尝试登记。
    virtual Result<std::size_t> pruneExpiredHistory(UtcTime now, PageSize limit, std::optional<UserId>) = 0;

    /// 与禁用账户共用事务，直接标记所有活动记录，无需先收集全部标识。
    virtual Result<void> markUserCancellation(UserId) = 0;
};
}  // namespace anof
