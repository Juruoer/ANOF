#include <anof/infrastructure/crypto/SodiumContentKeyStore.h>
#include <anof/infrastructure/crypto/internal/ContentProtection.h>
#include <anof/infrastructure/crypto/internal/RandomUuid.h>
#include <anof/infrastructure/crypto/internal/SodiumSupport.h>
#include <anof/infrastructure/system/internal/InstanceFiles.h>
#include <fcntl.h>
#include <unistd.h>

#include <cerrno>

namespace anof::infrastructure::crypto {
namespace {
using Fd = system::detail::OwnedFd;
using Path = std::filesystem::path;
bool same(const struct stat& x, const struct stat& y) {
    return x.st_ino == y.st_ino && x.st_dev == y.st_dev;
}
bool trusted(int fd, const std::vector<Path>& roots) {
    struct stat s{};
    if (fstat(fd, &s) || !S_ISDIR(s.st_mode) || (s.st_uid && s.st_uid != geteuid()) || (s.st_mode & 0022)) return false;
    for (const auto& path : roots) {
        struct stat excluded{};
        if (::stat(path.c_str(), &excluded) == 0) {
            if (same(s, excluded)) return false;
        } else if (errno != ENOENT)
            return false;
    }
    return true;
}
Fd openKey(const Path& path, const std::vector<Path>& excluded) {
    constexpr int flags = O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW | O_PATH;
    Fd parent(::open("/", flags));
    if (!trusted(parent.get(), excluded)) return Fd();
    for (const auto& part : path.parent_path().relative_path()) {
        Fd next(::openat(parent.get(), part.c_str(), flags));
        if (!trusted(next.get(), excluded)) return Fd();
        parent = std::move(next);
    }
    auto file = system::detail::openPrivateFile(parent.get(), path.filename().c_str(), false);
    if (!file) return Fd();
    return std::move(file).value();
}
bool loadKey(const Path& path, const std::vector<Path>& roots, detail::ContentKey& key) {
    auto fd = openKey(path, roots);
    struct stat before{}, after{};
    if (fd.get() < 0 || fstat(fd.get(), &before) || before.st_size != 32) return false;
    std::size_t n = 0;
    while (n < key.bytes.size()) {
        auto count = read(fd.get(), key.bytes.data() + n, key.bytes.size() - n);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return false;
        n += static_cast<std::size_t>(count);
    }
    auto check = openKey(path, roots);
    return !fstat(check.get(), &after) && same(before, after) && after.st_size == 32 &&
           before.st_ctim.tv_sec == after.st_ctim.tv_sec && before.st_ctim.tv_nsec == after.st_ctim.tv_nsec &&
           !sodium_is_zero(key.bytes.data(), 32);
}
class Keys final : public ContentKeyStore {
public:
    ContentResult<std::unique_ptr<ContentProtection>> load(const ContentConfiguration& cfg, const std::vector<Path>& roots,
                                                           std::optional<ContentBinding> expected) override {
        if (!validateContentConfiguration(cfg) || roots.empty()) return ContentError::InvalidKeyFile;
        for (const auto& root : roots)
            if (!root.is_absolute() || !validateContentConfiguration(cfg, root)) return ContentError::InvalidKeyFile;
        if (expected && (!expected->valid() || expected->format != cfg.format)) return ContentError::BindingMismatch;
        auto value = std::make_unique<detail::SodiumContentProtection>();
        if (cfg.format != ContentFormat::Plain) {
            if (!loadKey(cfg.keyFile, roots, value->key)) return ContentError::InvalidKeyFile;
            constexpr char prefix[] = "ANOF-CONTENT-KEY-V1";
            crypto_hash_sha256_state state;
            std::array<unsigned char, 32> hash{};
            crypto_hash_sha256_init(&state);
            crypto_hash_sha256_update(&state, reinterpret_cast<const unsigned char*>(prefix), sizeof(prefix) - 1);
            crypto_hash_sha256_update(&state, value->key.bytes.data(), 32);
            crypto_hash_sha256_final(&state, hash.data());
            sodium_memzero(&state, sizeof(state));
            if (expected && sodium_memcmp(expected->keyId->bytes().data(), hash.data(), 32)) return ContentError::BindingMismatch;
            value->identity = { cfg.format, Sha256(hash) };
        }
        return std::unique_ptr<ContentProtection>(std::move(value));
    }
};
class Generator final : public ContentIdGenerator {
public:
    Result<ContentId> contentId() override {
        std::array<unsigned char, 16> bytes{};
        randombytes_buf(bytes.data(), bytes.size());
        return detail::uuidFromRandomBytes<ContentId>(bytes);
    }
};
}  // namespace
Result<std::unique_ptr<ContentKeyStore>> makeSodiumContentKeyStore() {
    if (!detail::initializeSodium()) return ErrorCode::InternalError;
    return std::unique_ptr<ContentKeyStore>(new Keys);
}
Result<std::unique_ptr<ContentIdGenerator>> makeSodiumContentIdGenerator() {
    if (!detail::initializeSodium()) return ErrorCode::InternalError;
    return std::unique_ptr<ContentIdGenerator>(new Generator);
}
}  // namespace anof::infrastructure::crypto
