// 为受保护内容测试准备独立于实例目录的密钥文件。

#pragma once
#include <sys/stat.h>

#include <boost/test/unit_test.hpp>
#include <cstdlib>
#include <filesystem>
#include <fstream>

namespace {
/// 在实例目录之外准备可选的临时密钥，由夹具析构负责清理。
struct TestKey {
    std::filesystem::path home, key;
    explicit TestKey(bool encrypted) {
        if (!encrypted) return;
        auto pattern = (std::filesystem::path(std::getenv("HOME")) / "anof-test-XXXXXX").string();
        BOOST_REQUIRE(::mkdtemp(pattern.data()));
        home = pattern;
        key = home / "secret";
        writeKey('k');
    }
    void writeKey(char value) {
        std::ofstream out(key, std::ios::binary);
        BOOST_REQUIRE(::chmod(key.c_str(), 0600) == 0);
        out << std::string(32, value);
        out.close();
        BOOST_REQUIRE(out);
    }
    ~TestKey() {
        std::error_code ec;
        if (!home.empty()) std::filesystem::remove_all(home, ec);
    }
};
}  // namespace
