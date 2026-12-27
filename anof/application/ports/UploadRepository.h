// 按任务和客户端请求标识查重，按代次推进上传并扫描待处理记录。

#pragma once
#include <anof/core/Page.h>
#include <anof/domain/transfer/TransferPolicy.h>

namespace anof {
/// 选择后台巡检范围，到期处理与终态记录裁剪使用不同条件。
enum class UploadScan { Active,
                        CleanupPending,
                        Expired,
                        RetentionElapsed };

/// 在同一快照中查询上传、统计占用或扫描恢复工作。
class UploadReader {
public:
    virtual ~UploadReader() = default;

    /// 读取指定上传，查无记录与读取失败分开返回。
    virtual Result<std::optional<Upload>> find(UploadId) = 0;

    /// 按用户和客户端操作号查重，不跨账户复用结果。
    virtual Result<std::optional<Upload>> findByClientId(UserId, OperationId) = 0;

    /// 统计该用户和实例的活动任务与保留记录。
    virtual Result<UploadCounts> counts(UserId) = 0;

    /// 按用户分页返回上传，续页从上一页位置之后开始。
    virtual Result<Page<Upload, UploadPosition>> list(UserId, PageSize, std::optional<UploadPosition>) = 0;

    /// 全局按 created_at/id seek；Expired 排除 COMMITTING；RetentionElapsed 排除 cleanup_pending。
    virtual Result<Page<Upload, UploadPosition>> scan(UploadScan, UtcTime now, PageSize,
                                                      std::optional<UploadPosition>) = 0;

    /// 活跃和终态 cleanup_pending 的 length-offset 总和，溢出为 IntegrityError。
    virtual Result<ByteCount> unwrittenCommitment() = 0;
};

/// 按代次维护任务进度和终态清理，关联账目由调用方同事务处理。
class UploadRepository : public UploadReader {
public:
    /// 使用默认登记策略。生产登记通过 UploadCapacityRepository 传入实例的实际阈值。
    virtual Result<void> insert(const Upload&) = 0;

    /// 按预期状态替换上传记录，拒绝过期或非法的状态迁移。
    /// 同一事务读取旧值，validateUploadReplacement，按 state/generation/offset 比较更新。
    /// 条件不符 Conflict；不存在 NotFound。禁止无条件覆盖；调用者负责授权与相关账本操作。
    virtual Result<void> replace(UploadId, UploadMatch expected, const Upload& replacement) = 0;

    /// 用户禁用的同一事务：全部非终态标记不可逆取消并递增 generation（已标记者不变）。
    /// 仅用于需要返回 ID 的调用；批量禁用和注销使用 markUserCancellation。
    virtual Result<std::vector<UploadId>> requestUserCancellation(UserId) = 0;

    /// 移除已满足遗忘条件的终态记录。
    /// 仅在 mayForgetUpload 且 generation 匹配时删除；不删除文件或扣账。
    virtual Result<void> eraseTerminal(UploadId, UploadGeneration expected, UtcTime now) = 0;
};
}  // namespace anof
