// 供检查、备份和恢复共享文件证据及持锁目标状态。

#pragma once
#include <anof/application/ports/MaintenanceFileStore.h>
#include <anof/domain/identity/InviteHistory.h>
#include <anof/domain/identity/Secrets.h>
#include <anof/domain/sharing/ShareSecrets.h>
#include <anof/infrastructure/system/internal/InstanceFiles.h>
#include <anof/infrastructure/system/internal/MaintenanceIo.h>
namespace anof::infrastructure::system::maintenance {
using detail::OwnedFd;
/// 构造带操作身份、失败阶段和已知效果的未完成报告。
MaintenanceFailure failure(const MaintenanceContext&, MaintenanceStage, MaintenanceError, MaintenanceOutcome = MaintenanceOutcome::NotStarted);
/// 将当前 errno 转成维护失败报告。操作可能已生效时标记结果未知。
MaintenanceFailure ioFailure(const MaintenanceContext&, MaintenanceStage, bool effect = false);
/// 相对父目录打开私有子目录，可按需创建。
Result<OwnedFd> directory(int parent, const std::string& name, bool create = false);
/// 从打开的文件采集身份、长度与时间戳。
Result<FileEvidence> evidence(int fd);
/// 比较同一文件两次采样的身份和变更证据。
bool same(const FileEvidence&, const FileEvidence&);
/// 分块计算文件摘要，目标为负时只读。借用所有描述符，写后同步由调用方负责。
Result<BackupFileDigest> hashCopy(const MaintenanceContext&, int source, int destination = -1, Io* io = nullptr);
/// 将缓冲区全部写入文件，处理短写与中断。失败不撤销之前写出的字节。
Result<void> writeAll(int, const void*, std::size_t, Io* io = nullptr);
/// 固定父目录并保存末级名称，供相对文件操作使用。
struct Location {
    OwnedFd parent;
    std::string name;
};
/// 从类型化文件键定位实例内位置，创建选项只用于所需目录。
Result<Location> locate(const InstanceLease&, const MaintenanceFileKey&, bool create = false);
/// 管理一次离线维护的暂存目录和最终目标锁，直到调用方结束本次操作。
/// 备份逐页累计索引，恢复保存已核验的清单和密钥绑定证据。只有封存后的目标才可发布。
/// 目标路径和暂存路径均由本对象持有，发布前须重新核对目录项和锁。
class Destination final : public MaintenanceDestination {
public:
    std::filesystem::path finalPath, stagePath;
    OwnedFd parent, lock, stage;
    mutable BackupIndexValidator index;
    mutable std::optional<BackupObjectIndex> finishedIndex;
    mutable NodeCount indexCount;
    mutable ByteCount indexBytes;
    mutable bool sealed = false;
    mutable bool failed = false;
    mutable std::optional<BackupManifest> restoreManifest;
    mutable std::optional<InstanceId> restorePrepared;
    mutable std::optional<PasswordHashLimits> restoreLimits;
    mutable std::optional<InviteKeyId> restoreKey;
    mutable std::optional<ShareKeyId> restoreShareKey;
    /// 返回目标的最终路径引用，路径由本对象持有。
    const std::filesystem::path& target() const noexcept override { return finalPath; }
    /// 返回当前暂存路径引用，发布后不能靠该路径判断目录是否存在。
    const std::filesystem::path& staging() const noexcept override { return stagePath; }
    /// 重新核对锁和目录项仍对应持有的描述符。
    Result<void> validate() const;
};
/// 检查具体目标的来源与有效性，结果只在原目标存活期间可用。
Result<const Destination*> destination(const MaintenanceDestination&);
}  // namespace anof::infrastructure::system::maintenance
