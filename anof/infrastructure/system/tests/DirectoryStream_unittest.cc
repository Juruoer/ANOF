// 在真实目录上核对离线枚举的描述符移交、失败清理与原句柄寿命。
#define BOOST_TEST_MODULE DirectoryStream
#include <anof/infrastructure/system/internal/DirectoryStream.h>
#include <anof/infrastructure/system/internal/InstanceFiles.h>
#include <fcntl.h>

#include <boost/test/unit_test.hpp>

namespace anof::infrastructure::system::detail {
namespace {
/// 统计当前进程打开的描述符，枚举流本身在每次采样中都占一个位置。
int descriptorCount() {
    auto closeStream = [](DIR* d) { ::closedir(d); };
    std::unique_ptr<DIR, decltype(closeStream)> dir(opendir("/proc/self/fd"), closeStream);
    BOOST_REQUIRE(dir);
    int count = 0;
    while (readdir(dir.get())) ++count;
    return count;
}
}  // namespace

// 复制失败时不调用建流函数，也不关闭调用者继续使用的目录。
BOOST_AUTO_TEST_CASE(duplicate_failure_preserves_directory) {
    OwnedFd source(::open(".", O_DIRECTORY | O_RDONLY));
    BOOST_REQUIRE(source.get() >= 0);
    auto* stream = openDirectoryStream(source.get(), [](int) { errno = EMFILE; return -1; }, [](int) -> DIR* { BOOST_FAIL("unexpected fdopendir"); return nullptr; });
    const int error = errno;
    BOOST_CHECK(!stream);
    BOOST_CHECK_EQUAL(error, EMFILE);
    BOOST_CHECK(::fcntl(source.get(), F_GETFD) >= 0);
}

// 真实 dup 后反复注入建流失败，不能留下任何匿名副本。
BOOST_AUTO_TEST_CASE(stream_failure_closes_only_duplicate) {
    OwnedFd source(::open(".", O_DIRECTORY | O_RDONLY));
    BOOST_REQUIRE(source.get() >= 0);
    const auto before = descriptorCount();
    for (int n = 0; n < 64; ++n) {
        auto* stream = openDirectoryStream(source.get(), ::dup, [](int) -> DIR* { errno = ENOMEM; return nullptr; });
        const int error = errno;
        BOOST_CHECK(!stream);
        BOOST_CHECK_EQUAL(error, ENOMEM);
    }
    BOOST_CHECK_EQUAL(descriptorCount(), before);
    BOOST_CHECK(::fcntl(source.get(), F_GETFD) >= 0);
}

// 成功后副本在 closedir 前保持有效，关闭后原目录仍可用。
BOOST_AUTO_TEST_CASE(stream_owns_duplicate_until_closed) {
    OwnedFd source(::open(".", O_DIRECTORY | O_RDONLY));
    BOOST_REQUIRE(source.get() >= 0);
    const auto before = descriptorCount();
    DIR* stream = openDirectoryStream(source.get());
    BOOST_REQUIRE(stream);
    int fd = dirfd(stream);
    BOOST_CHECK_NE(fd, source.get());
    BOOST_CHECK(::fcntl(fd, F_GETFD) >= 0);
    BOOST_CHECK_EQUAL(::closedir(stream), 0);
    BOOST_CHECK_EQUAL(::fcntl(fd, F_GETFD), -1);
    BOOST_CHECK(::fcntl(source.get(), F_GETFD) >= 0);
    BOOST_CHECK_EQUAL(descriptorCount(), before);
}
}  // namespace anof::infrastructure::system::detail
