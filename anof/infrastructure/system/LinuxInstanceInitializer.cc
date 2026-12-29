#include <anof/application/maintenance/PrepareInstance.h>
#include <anof/infrastructure/config/internal/ConfigurationText.h>
#include <anof/infrastructure/crypto/SodiumContentKeyStore.h>
#include <anof/infrastructure/system/LinuxInstanceInitializer.h>
#include <anof/infrastructure/system/internal/BoundedFileRead.h>
#include <anof/infrastructure/system/internal/InitializationFiles.h>
#include <anof/infrastructure/system/internal/InstanceFiles.h>
#include <anof/infrastructure/system/internal/InviteKeys.h>
#include <anof/infrastructure/system/internal/ShareKeys.h>
#include <dirent.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <new>
#include <optional>

namespace anof::infrastructure::system {
namespace {
using detail::initializationErrno;
using detail::initializationError;
using detail::InitializationFileOps;
using detail::OwnedFd;

/// 原子占用目标名，已有文件即使内容一致也不覆盖。
int renameNoReplace(int from, const char* source, int to, const char* target) {
    return static_cast<int>(::syscall(SYS_renameat2, from, source, to, target, RENAME_NOREPLACE));
}
/// 将读取结果与当时打开的文件身份一起交给续作检查。
struct ReadFile {
    std::string text;
    struct stat status;
};
/// 限量读取私有文件并保留其属性，便于下一阶段识别替换。
InitResult<ReadFile> readFile(int directory, const char* name, std::size_t limit, InitStage stage) {
    auto file = detail::openPrivateFile(directory, name, false);
    if (!file) return initializationError(file.error().code, stage);
    auto text = detail::readBoundedFile(file.value().get(), limit, ErrorCode::IntegrityError);
    if (!text) return initializationError(text.error().code, stage);
    struct stat status {
    }, named{};
    if (::fstat(file.value().get(), &status) != 0 || ::fstatat(directory, name, &named, AT_SYMLINK_NOFOLLOW) != 0)
        return initializationErrno(errno, stage);
    if (status.st_dev != named.st_dev || status.st_ino != named.st_ino) return InitFailure{ InitError::IntegrityError, stage };
    return ReadFile{ std::move(text).value(), status };
}
/// 续作要求完整配置，缺失时不能回退到启动默认值。
InitResult<InstanceConfiguration> configuration(int directory, InitStage stage) {
    auto file = readFile(directory, "config.toml", 65536, stage);
    if (!file) return file.error();
    auto parsed = config::detail::parseConfiguration(file.value().text, true, true);
    if (!parsed) return initializationError(parsed.error().code, stage);
    return std::move(parsed).value();
}
/// 同步初始化文件或所在目录。目录项发布后，同步失败须报告发布结果未知。
InitResult<void> syncFile(int fd, const InitializationFileOps& ops, InitStage stage, bool published) {
    int result;
    do {
        result = ops.sync(fd);
    } while (result != 0 && errno == EINTR);
    if (result == 0) return {};
    if (published) return InitFailure{ InitError::PublicationOutcomeUnknown, stage };
    return initializationErrno(errno, stage);
}
/// 先持久化临时文件，再以不覆盖方式发布并同步目录。
InitResult<void> publish(int directory, int root, const char* name, std::string_view text, const InitializationIdentity& identity,
                         const InitializationFileOps& ops, InitStage stage, bool reuseTemporary) {
    const auto temporary = std::string(".") + name + "." + identity.operationId.toString() + ".tmp";
    OwnedFd file(::openat(directory, temporary.c_str(), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK, 0600));
    bool reused = false;
    if (file.get() < 0) {
        if (errno != EEXIST || !reuseTemporary) return initializationErrno(errno, stage);
        // 只复用本 operation 的已完整写出文件；不截断、不改写、不扫描清理。
        auto previous = readFile(directory, temporary.c_str(), 4096, stage);
        if (!previous) return previous.error();
        ContentBinding binding;
        auto marker = detail::parseFormat(previous.value().text, stage, &binding);
        if (!marker) return marker.error();
        if (marker.value() != identity.instanceId || !(binding == identity.content)) return InitFailure{ InitError::IntegrityError, stage };
        auto opened = detail::openPrivateFile(directory, temporary.c_str(), true);
        if (!opened) return initializationError(opened.error().code, stage);
        file = std::move(opened).value();
        struct stat status {};
        if (::fstat(file.get(), &status) != 0) return initializationErrno(errno, stage);
        if (status.st_dev != previous.value().status.st_dev || status.st_ino != previous.value().status.st_ino)
            return InitFailure{ InitError::IntegrityError, stage };
        reused = true;
    }
    auto valid = detail::validatePrivateFile(file.get(), true);
    if (!valid) return initializationError(valid.error().code, stage);
    if (!reused) {
        std::size_t offset = 0;
        while (offset < text.size()) {
            const auto count = ops.write(file.get(), text.data() + offset, text.size() - offset);
            if (count < 0) {
                if (errno == EINTR) continue;
                return initializationErrno(errno, stage);
            }
            if (count == 0 || static_cast<std::size_t>(count) > text.size() - offset) return InitFailure{ InitError::IoError, stage };
            offset += static_cast<std::size_t>(count);
        }
    }
    auto synced = syncFile(file.get(), ops, stage, false);
    if (!synced) return synced.error();
    // 写入始终指向已打开的文件，改名却按名字操作，因此需重新比对。
    struct stat held {
    }, named{};
    if (::fstat(file.get(), &held) != 0 || ::fstatat(directory, temporary.c_str(), &named, AT_SYMLINK_NOFOLLOW) != 0)
        return initializationErrno(errno, stage);
    if (held.st_dev != named.st_dev || held.st_ino != named.st_ino) return InitFailure{ InitError::IntegrityError, stage };
    if (ops.renameNoReplace(directory, temporary.c_str(), directory, name) != 0) {
        // EIO 等错误不能证明名字未发布；已知未执行的冲突/权限等错误保留具体分类。
        if (errno == EIO || errno == EINTR) return InitFailure{ InitError::PublicationOutcomeUnknown, stage };
        return initializationErrno(errno, stage);
    }
    synced = syncFile(directory, ops, stage, true);
    if (!synced) return synced.error();
    return syncFile(root, ops, stage, true);
}
/// 创建前检查整个根目录，遇到未知条目即停止。
InitResult<void> emptyRoot(int directory) {
    struct stat status {};
    if (::fstatat(directory, ".anof", &status, AT_SYMLINK_NOFOLLOW) == 0)
        return InitFailure{ InitError::AlreadyExists, InitStage::CreateDirectory };
    if (errno != ENOENT) return initializationErrno(errno, InitStage::CreateDirectory);
    OwnedFd copy(::openat(directory, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (copy.get() < 0) return initializationErrno(errno, InitStage::CreateDirectory);
    const int duplicate = ::fcntl(copy.get(), F_DUPFD_CLOEXEC, 0);
    if (duplicate < 0) return initializationErrno(errno, InitStage::CreateDirectory);
    DIR* opened = ::fdopendir(duplicate);
    if (!opened) {
        const int error = errno;
        ::close(duplicate);
        return initializationErrno(error, InitStage::CreateDirectory);
    }
    std::unique_ptr<DIR, int (*)(DIR*)> entries(opened, ::closedir);
    for (;;) {
        errno = 0;
        const auto* entry = ::readdir(entries.get());
        if (!entry) {
            if (errno) return initializationErrno(errno, InitStage::CreateDirectory);
            return {};
        }
        if (std::strcmp(entry->d_name, ".") == 0 || std::strcmp(entry->d_name, "..") == 0) continue;
        return InitFailure{ std::strcmp(entry->d_name, ".anof") == 0 ? InitError::AlreadyExists : InitError::InvalidInput,
                            InitStage::CreateDirectory };
    }
}

/// 核对配置解析出的内容保护与待发布的绑定。
bool validKey(const InstanceConfiguration& config, const std::filesystem::path& root, const ContentBinding& binding) {
    auto keys = crypto::makeSodiumContentKeyStore();
    return keys && !std::holds_alternative<ContentError>(keys.value()->load(config.content, { root }, binding));
}

/// 用同一份实例锁和创建证据串联配置写入、格式发布与待完成标记清理。
/// 每次推进前重新核对现场。重新打开的租约可以续作，但不能重获首次创建密钥的资格。
class LinuxInitializationLease final : public InitializationLease {
public:
    LinuxInitializationLease(std::unique_ptr<InstanceLease> lease, InitializationIdentity identity, struct stat pending,
                             InitializationFileOps ops, std::optional<InstanceConfiguration> config, bool resumed)
        : lease_(std::move(lease)), identity_(identity), pending_(pending), ops_(ops), configuration_(std::move(config)), resumed_(resumed) {}
    /// 尝试取得一次创建邀请密钥的资格，只有首次创建者能够成功。
    bool takeFreshShareKeySlot() const { return !resumed_ && std::exchange(freshShare_, false); }
    bool takeFreshKeySlot() const { return !resumed_ && std::exchange(fresh_, false); }
    const InstanceLease& lease() const override { return *lease_; }
    const InitializationIdentity& identity() const override { return identity_; }
    /// 首次发布完整配置，重开的租约不能改写已有配置。
    InitResult<void> writeConfiguration(const InstanceConfiguration& value) override {
        constexpr auto stage = InitStage::WriteConfiguration;
        try {
            if (auto failure = preflight(stage)) return *failure;
            if (resumed_ || configuration_) return InitFailure{ InitError::AlreadyExists, stage };
            if (!validKey(value, lease_->root(), identity_.content)) return InitFailure{ InitError::IntegrityError, stage };
            auto text = config::detail::serializeConfiguration(value);
            if (!text) return initializationError(text.error().code, stage);
            struct stat existing {};
            if (::fstatat(directory(), "config.toml", &existing, AT_SYMLINK_NOFOLLOW) == 0)
                return InitFailure{ InitError::AlreadyExists, stage };
            if (errno != ENOENT) return initializationErrno(errno, stage);
            auto written = publish(directory(), root(), "config.toml", text.value(), identity_, ops_, stage, false);
            if (!written) return written.error();
            configuration_ = value;
            return {};
        } catch (const std::bad_alloc&) {
            return InitFailure{ InitError::InternalError, stage };
        } catch (const std::filesystem::filesystem_error&) {
            return InitFailure{ InitError::IoError, stage };
        }
    }
    /// 核对配置和待完成标记后发布格式，允许重新确认匹配的结果。
    InitResult<void> publishFormat() override {
        constexpr auto stage = InitStage::PublishFormat;
        published_ = false;
        try {
            if (auto failure = preflight(stage)) return *failure;
            const auto configured = checkConfiguration(stage);
            if (configured) return *configured;
            auto content = detail::openContentDirectories(directory());
            if (!content) return initializationError(content.error().code, stage);
            for (const auto& fd : content.value()) {
                if (auto result = syncFile(fd.get(), ops_, stage, false); !result) return result.error();
            }
            auto marker = readFile(directory(), "instance.json", 4096, stage);
            if (marker) {
                if (auto result = matchingFormat(marker.value().text, stage); !result) return result.error();
                // 已发布内容不重写；重新同步保证上次发布结果未知后的显式 finish 可完成。
                auto file = detail::openPrivateFile(directory(), "instance.json", false);
                if (!file) return initializationError(file.error().code, stage);
                if (auto result = syncFile(file.value().get(), ops_, stage, true); !result) return result.error();
                if (auto result = syncFile(directory(), ops_, stage, true); !result) return result.error();
                if (auto result = syncFile(root(), ops_, stage, true); !result) return result.error();
                published_ = true;
                return {};
            }
            if (marker.error().code != InitError::NotFound) return marker.error();
            if (auto result = publish(directory(), root(), "instance.json", detail::formatText(identity_), identity_, ops_,
                                      stage, true);
                !result)
                return result.error();
            published_ = true;
            return {};
        } catch (const std::bad_alloc&) {
            return InitFailure{ InitError::InternalError, stage };
        } catch (const std::filesystem::filesystem_error&) {
            return InitFailure{ InitError::IoError, stage };
        }
    }
    /// 格式已匹配才允许删除待完成标记，删除后还须同步目录。
    InitResult<void> clearPending() override {
        constexpr auto stage = InitStage::ClearPending;
        if (!published_) return InitFailure{ InitError::IncompleteInitialization, stage };
        try {
            if (auto failure = preflight(stage)) return *failure;
            const auto configured = checkConfiguration(stage);
            if (configured) return *configured;
            auto marker = readFile(directory(), "instance.json", 4096, stage);
            if (!marker) return marker.error();
            if (auto result = matchingFormat(marker.value().text, stage); !result) return result.error();
            // preflight 核对本次 pending 的内容及 inode；不删除未知操作标记。
            if (ops_.unlink(directory(), "initialization.pending", 0) != 0) {
                if (errno == EIO || errno == EINTR) return InitFailure{ InitError::PublicationOutcomeUnknown, stage };
                return initializationErrno(errno, stage);
            }
            return syncFile(directory(), ops_, stage, true);
        } catch (const std::bad_alloc&) {
            return InitFailure{ InitError::InternalError, stage };
        } catch (const std::filesystem::filesystem_error&) {
            return InitFailure{ InitError::IoError, stage };
        }
    }

private:
    int directory() const { return detail::instanceDirectory(*lease_).value(); }
    int root() const { return detail::instanceRootDirectory(*lease_).value(); }
    /// 再次核对锁、待完成文件身份和内容目录，防止阶段间替换。
    std::optional<InitFailure> preflight(InitStage stage) {
        auto valid = detail::validateInstanceLease(*lease_);
        if (!valid) return initializationError(valid.error().code, stage);
        auto pending = readFile(directory(), "initialization.pending", 4096, stage);
        if (!pending) return pending.error();
        auto identity = detail::parsePending(pending.value().text, stage);
        if (!identity) return identity.error();
        if (identity.value().instanceId != identity_.instanceId || identity.value().operationId != identity_.operationId ||
            !(identity.value().content == identity_.content) || pending.value().status.st_dev != pending_.st_dev ||
            pending.value().status.st_ino != pending_.st_ino)
            return InitFailure{ InitError::IntegrityError, stage };
        auto content = detail::openContentDirectories(directory());
        if (!content) return initializationError(content.error().code, stage);
        return {};
    }
    /// 从磁盘重读配置并核对内容密钥及原配置快照。
    std::optional<InitFailure> checkConfiguration(InitStage stage) {
        if (!configuration_) return InitFailure{ InitError::IncompleteInitialization, stage };
        auto stored = configuration(directory(), stage);
        if (!stored) return stored.error();
        if ((!validKey(stored.value(), lease_->root(), identity_.content)) ||
            !config::detail::sameConfiguration(*configuration_, stored.value()))
            return InitFailure{ InitError::IntegrityError, stage };
        return {};
    }
    /// 判断现有格式能否作为本次初始化已发布的证据。
    InitResult<void> matchingFormat(std::string_view text, InitStage stage) {
        ContentBinding binding;
        auto marker = detail::parseFormat(text, stage, &binding);
        if (!marker) return marker.error();
        if (marker.value() != identity_.instanceId || !(binding == identity_.content)) return InitFailure{ InitError::IntegrityError, stage };
        return {};
    }
    std::unique_ptr<InstanceLease> lease_;
    InitializationIdentity identity_;
    struct stat pending_;
    InitializationFileOps ops_;
    std::optional<InstanceConfiguration> configuration_;
    mutable bool fresh_ = true, freshShare_ = true;
    bool resumed_;
    bool published_ = false;
};

/// 为新建或待完成的实例取得初始化租约。创建使用保存的配置副本，未提供配置时只允许续作。
/// 成功后由租约持有实例锁，调用方通过租约完成后续发布。
class LinuxInstanceInitializer final : public InstanceInitializer {
public:
    explicit LinuxInstanceInitializer(InitializationFileOps ops, std::optional<InstanceConfiguration> cfg = {})
        : ops_(ops), config_(std::move(cfg)) {}
    /// 只在空目录启动创建，失败保留已落盘的阶段证据。
    InitResult<std::unique_ptr<InitializationLease>> create(const std::filesystem::path& path, const InitializationIdentity& identity) override {
        auto stage = InitStage::CreateDirectory;
        try {
            if (!config_ || !validKey(*config_, path, identity.content))
                return InitFailure{ InitError::InvalidInput, InitStage::Validate };
            auto root = detail::openInstanceRoot(path);
            if (!root)
                return initializationError(root.error().code,
                                           root.error().code == ErrorCode::InvalidArgument ? InitStage::Validate : stage);
            auto empty = emptyRoot(root.value().rootFd.get());
            if (!empty) return empty.error();
            if (::mkdirat(root.value().rootFd.get(), ".anof", 0700) != 0) return initializationErrno(errno, stage);
            struct stat created {};
            if (::fstatat(root.value().rootFd.get(), ".anof", &created, AT_SYMLINK_NOFOLLOW) != 0)
                return initializationErrno(errno, stage);
            if (!S_ISDIR(created.st_mode) || created.st_uid != ::geteuid() || (created.st_mode & 07777) != 0700)
                return InitFailure{ InitError::IntegrityError, stage };
            // 复用路径检查并核对持有 root，避免在不同目录上获得锁。
            auto directories = detail::openInstanceDirectories(root.value().root);
            if (!directories) return initializationError(directories.error().code, stage);
            struct stat held {
            }, opened{};
            if (::fstat(root.value().rootFd.get(), &held) != 0 || ::fstat(directories.value().rootFd.get(), &opened) != 0)
                return initializationErrno(errno, stage);
            if (held.st_dev != opened.st_dev || held.st_ino != opened.st_ino) return InitFailure{ InitError::IntegrityError, stage };
            stage = InitStage::AcquireLock;
            auto locked = detail::acquireInstanceLease(std::move(directories).value(), true);
            if (!locked)
                return locked.error().code == ErrorCode::Conflict ? InitFailure{ InitError::Busy, stage }
                                                                  : initializationError(locked.error().code, stage);
            stage = InitStage::WritePending;
            auto synced = syncFile(detail::instanceLockFile(*locked.value()).value(), ops_, stage, false);
            if (!synced) return synced.error();
            const int directory = detail::instanceDirectory(*locked.value()).value();
            auto written = publish(directory, root.value().rootFd.get(), "initialization.pending",
                                   detail::pendingText(identity), identity, ops_, stage, false);
            if (!written) return written.error();
            stage = InitStage::CreateDirectory;
            for (const char* name : { "uploads", "objects", "quarantine" }) {
                if (::mkdirat(directory, name, 0700) != 0) return initializationErrno(errno, stage);
            }
            auto content = detail::openContentDirectories(directory);
            if (!content) return initializationError(content.error().code, stage);
            for (const auto& fd : content.value()) {
                if (auto result = syncFile(fd.get(), ops_, stage, false); !result) return result.error();
            }
            if (auto result = syncFile(directory, ops_, stage, false); !result) return result.error();
            auto pending = readFile(directory, "initialization.pending", 4096, stage);
            if (!pending) return pending.error();
            std::unique_ptr<InitializationLease> init(new LinuxInitializationLease(
                std::move(locked).value(), identity, pending.value().status, ops_, std::nullopt, false));
            auto keys = makeLinuxInviteKeyStore();
            if (!keys) return initializationError(keys.error().code, stage);
            auto createdKey = keys.value()->create(*init);
            if (!createdKey) return createdKey.error();
            auto shares = makeLinuxShareKeyStore();
            if (!shares) return initializationError(shares.error().code, stage);
            auto createdShare = shares.value()->create(*init);
            if (!createdShare) return createdShare.error();
            return init;
        } catch (const std::bad_alloc&) {
            return InitFailure{ InitError::InternalError, stage };
        } catch (const std::filesystem::filesystem_error&) {
            return InitFailure{ InitError::IoError, stage };
        }
    }
    /// 重新锁住同一实例，从待完成标记恢复身份，不补建缺失文件。
    InitResult<std::unique_ptr<InitializationLease>> openPending(const std::filesystem::path& path) override {
        auto stage = InitStage::AcquireLock;
        try {
            auto directories = detail::openInstanceDirectories(path);
            if (!directories) return initializationError(directories.error().code, stage);
            auto locked = detail::acquireInstanceLease(std::move(directories).value(), false);
            if (!locked) {
                if (locked.error().code == ErrorCode::Conflict) return InitFailure{ InitError::Busy, stage };
                if (locked.error().code == ErrorCode::NotFound) return InitFailure{ InitError::IncompleteInitialization, stage };
                return initializationError(locked.error().code, stage);
            }
            stage = InitStage::Verify;
            const int directory = detail::instanceDirectory(*locked.value()).value();
            auto pending = readFile(directory, "initialization.pending", 4096, stage);
            if (!pending)
                return pending.error().code == InitError::NotFound
                           ? InitFailure{ InitError::IncompleteInitialization, stage }
                           : pending.error();
            auto identity = detail::parsePending(pending.value().text, stage);
            if (!identity) return identity.error();
            auto content = detail::openContentDirectories(directory);
            if (!content)
                return content.error().code == ErrorCode::NotFound
                           ? InitFailure{ InitError::IncompleteInitialization, stage }
                           : initializationError(content.error().code, stage);
            auto config = configuration(directory, stage);
            if (!config)
                return config.error().code == InitError::NotFound
                           ? InitFailure{ InitError::IncompleteInitialization, stage }
                           : config.error();
            if (!validKey(config.value(), path, identity.value().content)) return InitFailure{ InitError::IntegrityError, stage };
            auto marker = readFile(directory, "instance.json", 4096, stage);
            if (marker) {
                ContentBinding binding;
                auto parsed = detail::parseFormat(marker.value().text, stage, &binding);
                if (!parsed) return parsed.error();
                if (parsed.value() != identity.value().instanceId || !(binding == identity.value().content))
                    return InitFailure{ InitError::IntegrityError, stage };
            } else if (marker.error().code != InitError::NotFound)
                return marker.error();
            return std::unique_ptr<InitializationLease>(
                new LinuxInitializationLease(std::move(locked).value(), identity.value(), pending.value().status, ops_,
                                             std::move(config).value(), true));
        } catch (const std::bad_alloc&) {
            return InitFailure{ InitError::InternalError, stage };
        } catch (const std::filesystem::filesystem_error&) {
            return InitFailure{ InitError::IoError, stage };
        }
    }

private:
    InitializationFileOps ops_;
    std::optional<InstanceConfiguration> config_;
};
}  // namespace

bool detail::takeFreshShareKeySlot(const InitializationLease& lease) {
    auto* local = dynamic_cast<const LinuxInitializationLease*>(&lease);
    return local && local->takeFreshShareKeySlot();
}
bool detail::takeFreshKeySlot(const InitializationLease& lease) {
    auto* local = dynamic_cast<const LinuxInitializationLease*>(&lease);
    return local && local->takeFreshKeySlot();
}

detail::InitializationFileOps detail::initializationFileOps() { return { ::write, ::fsync, renameNoReplace, ::unlinkat }; }
InitResult<std::unique_ptr<InstanceInitializer>> detail::makeLinuxInstanceInitializerWith(InitializationFileOps ops) {
    if (!ops.write || !ops.sync || !ops.renameNoReplace || !ops.unlink) return InitFailure{ InitError::InvalidInput, InitStage::Validate };
    try {
        return std::unique_ptr<InstanceInitializer>(new LinuxInstanceInitializer(ops, InstanceConfiguration{}));
    } catch (const std::bad_alloc&) {
        return InitFailure{ InitError::InternalError, InitStage::Validate };
    }
}
InitResult<std::unique_ptr<InstanceInitializer>> makeLinuxContentInitializer() {
    return std::unique_ptr<InstanceInitializer>(new LinuxInstanceInitializer(detail::initializationFileOps()));
}
InitResult<std::unique_ptr<InstanceInitializer>> makeLinuxContentInitializer(const InstanceConfiguration& cfg) {
    if (!validateInstanceConfiguration(cfg)) return InitFailure{ InitError::InvalidInput, InitStage::Validate };
    return std::unique_ptr<InstanceInitializer>(new LinuxInstanceInitializer(detail::initializationFileOps(), cfg));
}
InitResult<std::unique_ptr<InstanceInitializer>> makeLinuxInstanceInitializer() {
    return detail::makeLinuxInstanceInitializerWith(detail::initializationFileOps());
}
}  // namespace anof::infrastructure::system
