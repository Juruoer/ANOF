// 集中管理 Linux 实例目录、私有文件及租约借出的描述符。

#pragma once

#include <anof/application/ports/InstancePreparation.h>
#include <sys/stat.h>

#include <array>
#include <utility>

namespace anof::infrastructure::system::detail {

/// 独占文件描述符，移动后源对象不再负责关闭，负值表示无资源。
class OwnedFd {
public:
    explicit OwnedFd(int fd = -1) noexcept : fd_(fd) {}
    ~OwnedFd();
    OwnedFd(const OwnedFd&) = delete;
    OwnedFd& operator=(const OwnedFd&) = delete;
    OwnedFd(OwnedFd&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
    OwnedFd& operator=(OwnedFd&& other) noexcept;
    int get() const noexcept { return fd_; }

private:
    int fd_;
};

/// 将校验过的路径和打开的目录一起持有。
struct InstanceRoot {
    std::filesystem::path root;
    OwnedFd rootFd;
};

/// 同时固定实例根与其下的私有目录，供相对访问使用。
struct InstanceDirectories {
    std::filesystem::path root;
    OwnedFd rootFd;
    OwnedFd anofFd;
};

/// 将保存的系统错误号转换成适配器可返回的错误类别。
ErrorCode filesystemError(int error) noexcept;
/// 按受控祖先规则打开绝对目录，末级不要求实例私有权限。
Result<InstanceRoot> openControlledDirectory(const std::filesystem::path& root);
/// 逐级打开并校验实例根目录。末级要求服务账户所有且权限为 0700。
Result<InstanceRoot> openInstanceRoot(const std::filesystem::path& root);
/// 在已验证的根目录下继续打开私有的 .anof。
Result<InstanceDirectories> openInstanceDirectories(const std::filesystem::path& root);
/// 打开已有私有文件并返回独占描述符。名称限单个路径组件，检查类型后才以读写模式打开，拒绝硬链接。
Result<OwnedFd> openPrivateFile(int directory, const char* name, bool writable);
/// 打开并验证固定内容目录。要求与 .anof 同设备，不创建或修复。
Result<std::array<OwnedFd, 3>> openContentDirectories(int anof);
/// 校验内容目录的属性和设备归属。测试可传入合成属性验证跨设备拒绝。
Result<void> validateContentDirectory(const struct stat& held, const struct stat& named, dev_t device);
/// 检查打开的私有普通文件，不改变权限或链接数。
Result<void> validatePrivateFile(int fd, bool writable);
/// 取得 Linux 租约固定的 .anof 目录描述符。仅在租约存活期间借用，不得关闭。
Result<int> instanceDirectory(const InstanceLease& lease);
/// 借用租约持有的实例根描述符，不得关闭。
Result<int> instanceRootDirectory(const InstanceLease& lease);
/// 借用租约持有的锁描述符，不得单独解锁。
Result<int> instanceLockFile(const InstanceLease& lease);
/// 重新核对目录与锁的路径身份，租约仍须存活。
Result<void> validateInstanceLease(const InstanceLease& lease);
/// 接管目录并非阻塞地加锁，createLock 为假时缺失的锁不能补建。
Result<std::unique_ptr<InstanceLease>> acquireInstanceLease(InstanceDirectories directories, bool createLock);

}  // namespace anof::infrastructure::system::detail
