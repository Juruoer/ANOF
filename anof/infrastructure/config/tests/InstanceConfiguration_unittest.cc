// 用受限目录和可控读操作验证配置边界、错误分类及资源释放。

#define BOOST_TEST_MODULE InstanceConfiguration
#include <anof/infrastructure/config/TomlInstanceConfiguration.h>
#include <anof/infrastructure/config/internal/ConfigurationText.h>
#include <anof/infrastructure/system/LinuxInstanceLock.h>
#include <anof/infrastructure/system/internal/BoundedFileRead.h>
#include <anof/infrastructure/system/internal/InstanceFiles.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <boost/test/unit_test.hpp>
#include <cerrno>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace anof;
using namespace anof::infrastructure;
namespace fs = std::filesystem;

namespace {
/// 用真实实例锁隔离每个配置文件，允许在读前替换目录项。
struct Fixture {
    fs::path root;
    std::unique_ptr<InstanceLockProvider> locks;
    std::unique_ptr<InstanceLease> lease;
    std::unique_ptr<InstanceConfigurationLoader> loader;
    Fixture() {
        BOOST_REQUIRE(::geteuid() != 0);
        char name[] = "/tmp/anof-config-XXXXXX";
        auto* directory = ::mkdtemp(name);
        BOOST_REQUIRE(directory);
        root = directory;
        BOOST_REQUIRE(::mkdir((root / ".anof").c_str(), 0700) == 0);
        auto provider = system::makeLinuxInstanceLockProvider();
        BOOST_REQUIRE(provider);
        locks = std::move(provider).value();
        auto acquired = locks->acquire(root);
        BOOST_REQUIRE(acquired);
        lease = std::move(acquired).value();
        auto factory = config::makeTomlInstanceConfigurationLoader();
        BOOST_REQUIRE(factory);
        loader = std::move(factory).value();
    }
    ~Fixture() {
        lease.reset();
        std::error_code ignored;
        fs::remove_all(root, ignored);
    }
    fs::path path() const { return root / ".anof/config.toml"; }
    void write(const std::string& text) {
        std::ofstream output(path(), std::ios::binary | std::ios::trunc);
        output << text;
        output.close();
        BOOST_REQUIRE(output.good());
        BOOST_REQUIRE(::chmod(path().c_str(), 0600) == 0);
    }
    void invalid(const std::string& text) {
        write(text);
        auto result = loader->load(*lease);
        BOOST_REQUIRE(!result);
        BOOST_CHECK(result.error().code == ErrorCode::InvalidArgument);
    }
    system::detail::OwnedFd open() {
        auto directory = system::detail::instanceDirectory(*lease);
        BOOST_REQUIRE(directory);
        auto file = system::detail::openPrivateFile(directory.value(), "config.toml", false);
        BOOST_REQUIRE(file);
        return std::move(file).value();
    }
};
const std::string enabled = "development_http = true\n";
/// 在同一进程比较失败前后的打开文件数。
std::size_t fdCount() {
    return static_cast<std::size_t>(std::distance(fs::directory_iterator("/proc/self/fd"), fs::directory_iterator{}));
}
}  // namespace

// 省略项按默认值填充，显式开关和字符串在文件关闭后仍有效。
BOOST_AUTO_TEST_CASE(defaults_explicit_opt_in_and_owned_values) {
    Fixture f;
    f.invalid("");
    f.invalid("# comment only\n");
    f.invalid("development_http = false\n");
    f.write(enabled);
    BOOST_REQUIRE(::chmod(f.path().c_str(), 0400) == 0);
    auto result = f.loader->load(*f.lease);
    BOOST_REQUIRE(result);
    const InstanceConfiguration defaults;
    BOOST_CHECK_EQUAL(result.value().listenAddress, defaults.listenAddress);
    BOOST_CHECK_EQUAL(result.value().port, defaults.port);
    BOOST_CHECK_EQUAL(result.value().metadataQueue, defaults.metadataQueue);
    BOOST_CHECK_EQUAL(result.value().httpInFlight, defaults.httpInFlight);
    BOOST_CHECK_EQUAL(result.value().shutdownGraceSeconds, defaults.shutdownGraceSeconds);
    BOOST_CHECK(result.value().developmentHttp);
    f.loader.reset();
    f.lease.reset();
    BOOST_CHECK_EQUAL(result.value().listenAddress, "127.0.0.1");
}

// 合法边界与等价的 TOML 整数写法应得到相同配置。
BOOST_AUTO_TEST_CASE(all_field_boundaries_and_toml_syntax) {
    Fixture f;
    for (const auto* text : {
             "port=0\nmetadata_queue=1\nhttp_in_flight=1\nshutdown_grace_seconds=0\n",
             "port=65535\nmetadata_queue=256\nhttp_in_flight=128\nshutdown_grace_seconds=30.0\n",
             "port=0x1f90\nmetadata_queue=2_56\nhttp_in_flight=128\nshutdown_grace_seconds=0.125\nlisten_address='127.0.0.1'\n" }) {
        f.write(enabled + text);
        auto result = f.loader->load(*f.lease);
        BOOST_REQUIRE(result);
    }
    f.write(enabled + "port=0\nmetadata_queue=1\nhttp_in_flight=1\nshutdown_grace_seconds=0.125\n");
    auto result = f.loader->load(*f.lease);
    BOOST_REQUIRE(result);
    BOOST_CHECK_EQUAL(result.value().port, 0);
    BOOST_CHECK_EQUAL(result.value().metadataQueue, 1U);
    BOOST_CHECK_EQUAL(result.value().httpInFlight, 1U);
    BOOST_CHECK_EQUAL(result.value().shutdownGraceSeconds, 0.125);
}

// 拒绝负数、超出目标类型的整数及非有限值。
BOOST_AUTO_TEST_CASE(negative_oversized_and_nonfinite_values) {
    Fixture f;
    for (const auto* text : {
             "port=-1", "port=65536", "port=9223372036854775807", "port=9223372036854775808",
             "metadata_queue=-1", "metadata_queue=0", "metadata_queue=257", "metadata_queue=9223372036854775807",
             "http_in_flight=-1", "http_in_flight=0", "http_in_flight=129", "http_in_flight=18446744073709551615",
             "shutdown_grace_seconds=-0.001", "shutdown_grace_seconds=30.001", "shutdown_grace_seconds=31",
             "shutdown_grace_seconds=nan", "shutdown_grace_seconds=+nan", "shutdown_grace_seconds=-nan",
             "shutdown_grace_seconds=inf", "shutdown_grace_seconds=+inf", "shutdown_grace_seconds=-inf",
             "shutdown_grace_seconds=1e999", "listen_address='0.0.0.0'",
             "listen_address='localhost'", "listen_address='127.0.0.1 '" }) f.invalid(enabled + text);
}

// 禁止隐式类型转换、未知字段和重复定义。
BOOST_AUTO_TEST_CASE(strict_types_unknown_and_duplicate_keys) {
    Fixture f;
    for (const auto* text : {
             "port=1.0", "port=true", "port='8080'", "metadata_queue=1.0", "http_in_flight=false",
             "listen_address=127", "shutdown_grace_seconds=true", "shutdown_grace_seconds='30'",
             "port=[]", "port={value=1}", "port=1979-05-27", "unknown=1", "[http]\nport=8080",
             "[port]\nvalue=8080", "port.value=8080", "[[port]]\nvalue=8080",
             "port=1\nport=2", "port=1\n\"port\"=2", "listen_address='127.0.0.1'\nlisten_address='127.0.0.1'" }) {
        f.invalid(enabled + text);
    }
    f.invalid("development_http='true'");
    f.invalid("development_http=1");
    f.invalid(enabled + enabled);
}

// 损坏文本和非法编码不能产生部分配置。
BOOST_AUTO_TEST_CASE(malformed_text_and_invalid_encoding) {
    Fixture f;
    f.invalid(enabled + "port = ");
    f.invalid(enabled + "listen_address = 'unterminated");
    f.invalid(enabled + std::string(1, '\0'));
    f.invalid(enabled + "# " + std::string(1, static_cast<char>(0xff)));
    f.invalid(enabled + "garbage trailing");
}

// 恰好达到字节上限仍可解析，多一个字节就拒绝。
BOOST_AUTO_TEST_CASE(exact_file_limit_and_oversize) {
    Fixture f;
    std::string text = enabled + "#";
    text.resize(65536, 'x');
    f.write(text);
    BOOST_CHECK(f.loader->load(*f.lease));
    text += 'x';
    f.invalid(text);
}

// 初始长度不能掩盖读取中增长，短读和中断应继续。
BOOST_AUTO_TEST_CASE(read_growth_short_reads_and_interruptions) {
    Fixture f;
    f.write(enabled);
    auto file = f.open();
    bool grew = false;
    auto growth = system::detail::readBoundedFileWith(file.get(), 65536, ErrorCode::InvalidArgument,
                                                      [&](int fd, void* output, std::size_t size) -> ssize_t {
                                                          auto count = ::read(fd, output, size);
                                                          if (!grew) {
                                                              grew = true;
                                                              std::ofstream(f.path(), std::ios::app) << std::string(65536, ' ');
                                                          }
                                                          return count;
                                                      });
    BOOST_REQUIRE(!growth);
    BOOST_CHECK(growth.error().code == ErrorCode::InvalidArgument);
    file = system::detail::OwnedFd{};
    f.write(enabled);
    file = f.open();
    bool interrupted = false;
    auto shortRead = system::detail::readBoundedFileWith(file.get(), 65536, ErrorCode::InvalidArgument,
                                                         [&](int fd, void* output, std::size_t size) -> ssize_t {
                                                             if (!interrupted) {
                                                                 interrupted = true;
                                                                 errno = EINTR;
                                                                 return -1;
                                                             }
                                                             return ::read(fd, output, std::min(size, std::size_t{ 3 }));
                                                         });
    BOOST_REQUIRE(shortRead);
    BOOST_CHECK_EQUAL(shortRead.value(), enabled);
}

// 文件读取失败须保留错误类别，失效描述符不能被当作空文件。
BOOST_AUTO_TEST_CASE(read_error_classification_and_invalid_fd) {
    Fixture f;
    f.write(enabled);
    auto file = f.open();
    auto result = system::detail::readBoundedFileWith(file.get(), 65536, ErrorCode::InvalidArgument,
                                                      [](int, void*, std::size_t) -> ssize_t { errno = EIO; return -1; });
    BOOST_REQUIRE(!result);
    BOOST_CHECK(result.error().code == ErrorCode::InternalError);
    auto invalid = system::detail::readBoundedFile(-1, 65536, ErrorCode::InvalidArgument);
    BOOST_REQUIRE(!invalid);
    BOOST_CHECK(invalid.error().code == ErrorCode::InternalError);
}

// 文件缺失、链接替换和非本适配器租约均不能绕过访问限制。
BOOST_AUTO_TEST_CASE(unsafe_files_missing_and_foreign_lease) {
    Fixture f;
    auto missing = f.loader->load(*f.lease);
    BOOST_REQUIRE(!missing);
    BOOST_CHECK(missing.error().code == ErrorCode::NotFound);
    f.write(enabled);
    BOOST_REQUIRE(::chmod(f.path().c_str(), 0644) == 0);
    auto unsafe = f.loader->load(*f.lease);
    BOOST_REQUIRE(!unsafe);
    BOOST_CHECK(unsafe.error().code == ErrorCode::IntegrityError);
    fs::remove(f.path());
    BOOST_REQUIRE(::mkfifo(f.path().c_str(), 0600) == 0);
    BOOST_CHECK(!f.loader->load(*f.lease));
    fs::remove(f.path());
    fs::create_directory(f.path());
    BOOST_CHECK(!f.loader->load(*f.lease));
    fs::remove(f.path());
    fs::create_symlink("instance.lock", f.path());
    BOOST_CHECK(!f.loader->load(*f.lease));
    fs::remove(f.path());
    fs::create_hard_link(f.root / ".anof/instance.lock", f.path());
    BOOST_CHECK(!f.loader->load(*f.lease));
    struct Fake final : InstanceLease {
        fs::path path{ "/" };
        const fs::path& root() const noexcept override { return path; }
    } fake;
    auto foreign = f.loader->load(fake);
    BOOST_REQUIRE(!foreign);
    BOOST_CHECK(foreign.error().code == ErrorCode::InvalidArgument);
}

// 解析失败只释放本次打开的资源，调用方仍持有实例锁。
BOOST_AUTO_TEST_CASE(failed_load_preserves_lease_and_closes_resources) {
    Fixture f;
    const auto before = fdCount();
    for (int i = 0; i < 16; ++i) f.invalid(enabled + "port=-1");
    BOOST_CHECK_EQUAL(fdCount(), before);
    auto conflict = f.locks->acquire(f.root);
    BOOST_REQUIRE(!conflict);
    BOOST_CHECK(conflict.error().code == ErrorCode::Conflict);
    BOOST_CHECK(!fs::exists(f.root / ".anof/metadata.sqlite3"));
    f.write(enabled);
    BOOST_CHECK(f.loader->load(*f.lease));
    BOOST_CHECK_EQUAL(fdCount(), before);
}

// 磁盘安全余量须保留默认值和单位，并拒绝错误类型。
BOOST_AUTO_TEST_CASE(disk_safety_round_trip_defaults_and_strict_types) {
    Fixture f;
    f.write(enabled);
    auto defaults = f.loader->load(*f.lease);
    BOOST_REQUIRE(defaults);
    BOOST_CHECK_EQUAL(defaults.value().diskSafety.minimum.value(), 1073741824);
    BOOST_CHECK_EQUAL(defaults.value().diskSafety.percent.value(), 5);
    for (auto minimum : { std::int64_t{ 0 }, std::int64_t{ 17 }, INT64_MAX }) {
        for (auto percent : { 0, 37, 100 }) {
            auto value = defaults.value();
            value.diskSafety = { ByteCount::from(minimum).value(), SafetyPercent::from(percent).value() };
            auto text = config::detail::serializeConfiguration(value);
            BOOST_REQUIRE(text);
            BOOST_CHECK(text.value().find("content_budget") == std::string::npos);
            f.write(text.value());
            auto loaded = f.loader->load(*f.lease);
            BOOST_REQUIRE(loaded);
            BOOST_CHECK(config::detail::sameConfiguration(value, loaded.value()));
            BOOST_CHECK(config::detail::parseConfiguration(text.value(), true));
        }
    }
    for (const char* bad : { "disk_safety_min_bytes=-1", "disk_safety_min_bytes=9223372036854775808",
                             "disk_safety_min_bytes=1.0", "disk_safety_min_bytes=true", "disk_safety_min_bytes='1'",
                             "disk_safety_percent=-1", "disk_safety_percent=101", "disk_safety_percent=5.0",
                             "disk_safety_percent=true", "content_budget_bytes=1", "disk_safety_percent=1\ndisk_safety_percent=2" }) f.invalid(enabled + bad);
}

// 完整配置序列化后能按严格模式读回。
BOOST_AUTO_TEST_CASE(m5_formal_configuration_roundtrip_and_complete_shape) {
    Fixture f;
    for (bool web : { false, true }) {
        InstanceConfiguration value;
        value.listenAddress = "::1";
        value.publicOrigin = "https://drive.example:8443";
        value.trustedProxies = { "127.0.0.1", "::1" };
        value.webEnabled = web;
        value.auditRetentionDays = AuditRetentionDays::from(3650).value();
        value.auditBatchSize = AuditBatchSize::from(1000).value();
        auto text = config::detail::serializeConfiguration(value);
        BOOST_REQUIRE(text);
        auto complete = config::detail::parseConfiguration(text.value(), true);
        BOOST_REQUIRE(complete);
        BOOST_CHECK(config::detail::sameConfiguration(value, complete.value()));
        f.write(text.value());
        auto loaded = f.loader->load(*f.lease);
        BOOST_REQUIRE(loaded);
        BOOST_CHECK(config::detail::sameConfiguration(value, loaded.value()));
        auto changed = value;
        changed.auditBatchSize = AuditBatchSize::from(1).value();
        BOOST_CHECK(!config::detail::sameConfiguration(value, changed));
    }
    BOOST_CHECK(!config::detail::parseConfiguration(enabled, true));
    BOOST_CHECK(!config::detail::parseConfiguration(enabled + "#" + std::string(65536, 'x')));
}

// 验证配置模式组合与字段值必须同时合法。
BOOST_AUTO_TEST_CASE(m5_strict_configuration_modes_and_values) {
    Fixture f;
    for (const char* invalid : { "web_enabled=true", "web_enabled=1", "public_origin=1",
                                 "public_origin='https://drive.example'", "trusted_proxies=['127.0.0.1']",
                                 "trusted_proxies='127.0.0.1'", "trusted_proxies=[true]", "audit_retention_days=6",
                                 "audit_retention_days=3651", "audit_retention_days=90.0", "audit_batch_size=0",
                                 "audit_batch_size=1001", "audit_batch_size='200'", "audit_batch_size=true",
                                 "audit_batch_size=1\naudit_batch_size=2" }) f.invalid(enabled + invalid);
    const std::string formal = "development_http=false\n";
    for (const char* invalid : { "public_origin='https://drive.example'",
                                 "public_origin='http://drive.example'\ntrusted_proxies=['127.0.0.1']",
                                 "public_origin='https://drive.example/'\ntrusted_proxies=['127.0.0.1']",
                                 "public_origin='https://drive.example'\ntrusted_proxies=['localhost']",
                                 "public_origin='https://drive.example'\ntrusted_proxies=['127.0.0.1','127.0.0.1']",
                                 "public_origin='https://drive.example'\ntrusted_proxies=['127.0.0.1','::1','::1']" })
        f.invalid(formal + invalid);
    f.write(enabled + "listen_address='::1'\naudit_retention_days=7\naudit_batch_size=1\n");
    BOOST_CHECK(f.loader->load(*f.lease));
}

// 传输速率与并发设置往返后仍受各自上限约束。
BOOST_AUTO_TEST_CASE(transfer_policy_configuration_roundtrip_and_ranges) {
    auto initial = config::detail::parseConfiguration(enabled);
    BOOST_REQUIRE(initial);
    const auto defaults = initial.value().transferPolicy;
    BOOST_CHECK_EQUAL(defaults.instanceMax.value(), 5);
    BOOST_CHECK_EQUAL(defaults.defaultUploads.value(), 2);
    BOOST_CHECK_EQUAL(defaults.downloadsPerUser.value(), 4);
    BOOST_CHECK_EQUAL(defaults.instanceDownloads.value(), 8);
    BOOST_CHECK_EQUAL(initial.value().sharing.maxConcurrentAnonymousDownloads.value(), 3);
    BOOST_CHECK_EQUAL(initial.value().sharing.maxAnonymousDownloadRateKibS.value(), 1024);
    BOOST_CHECK_EQUAL(defaults.totalRates.download.value(), 0);
    BOOST_CHECK_EQUAL(defaults.defaultRates.upload.value(), 0);
    BOOST_CHECK_EQUAL(defaults.defaultRates.download.value(), 0);
    for (int n : { 1, 10, 16 }) {
        auto value = initial.value();
        auto count = TransferCount::from(n).value();
        value.transferPolicy = { count, count, count, { TransferRate::from(1048576).value(), TransferRate::from(1).value() } };
        auto text = config::detail::serializeConfiguration(value);
        BOOST_REQUIRE(text);
        auto restored = config::detail::parseConfiguration(text.value(), true);
        BOOST_REQUIRE(restored);
        BOOST_CHECK(config::detail::sameConfiguration(value, restored.value()));
    }
    for (auto key : { "max_concurrent_uploads_total", "max_concurrent_downloads_total", "default_concurrent_uploads",
                      "default_concurrent_downloads" })
        for (auto invalid : { "0", "17", "1.0", "true" })
            BOOST_CHECK(!config::detail::parseConfiguration(enabled + key + "=" + invalid));
    for (auto key : { "default_upload_rate_kib_s", "default_download_rate_kib_s", "max_upload_rate_kib_s_total", "max_download_rate_kib_s_total" })
        for (auto invalid : { "-1", "1048577", "1.0", "false" })
            BOOST_CHECK(!config::detail::parseConfiguration(enabled + key + "=" + invalid));
}

// 上传名额、期限和巡检批量应随完整配置保留。
BOOST_AUTO_TEST_CASE(format_ten_upload_settings_round_trip) {
    auto initial = config::detail::parseConfiguration(enabled);
    BOOST_REQUIRE(initial);
    auto& v = initial.value();
    BOOST_CHECK_EQUAL(v.uploads.capacity.activeUser.value(), 128);
    BOOST_CHECK_EQUAL(v.uploads.capacity.activeInstance.value(), 0);
    BOOST_CHECK_EQUAL(v.uploads.capacity.recordsUser.value(), 0);
    BOOST_CHECK_EQUAL(v.uploads.capacity.recordsInstance.value(), 0);
    BOOST_CHECK_EQUAL(v.uploads.time.idle.value(), 7);
    BOOST_CHECK_EQUAL(v.uploads.time.lifetime.value(), 30);
    BOOST_CHECK_EQUAL(v.uploads.time.retention.value(), 7);
    BOOST_CHECK_EQUAL(v.uploads.scanBatch.value(), 64);
    BOOST_CHECK_EQUAL(v.uploads.pruneBatch.value(), 100);
    for (const auto* invalid : { "max_concurrent_transfers=5", "max_concurrent_downloads_per_user=2",
                                 "max_active_uploads_per_user=0", "max_active_uploads_total=100001",
                                 "max_upload_records_total=2147483648", "max_upload_records_per_user=-1",
                                 "upload_idle_timeout_days=31", "upload_max_lifetime_days=0",
                                 "upload_history_retention_days=3651", "upload_scan_batch_size=201",
                                 "upload_history_prune_batch_size=0" })
        BOOST_CHECK(!config::detail::parseConfiguration(enabled + invalid));
    auto input = enabled +
                 "max_active_uploads_per_user=100000\nmax_active_uploads_total=0\n"
                 "max_upload_records_per_user=2147483647\nmax_upload_records_total=0\n"
                 "upload_idle_timeout_days=3\nupload_max_lifetime_days=3650\nupload_history_retention_days=1\n"
                 "upload_scan_batch_size=1\nupload_history_prune_batch_size=200\n"
                 "default_concurrent_uploads=2\ndefault_concurrent_downloads=3\n"
                 "max_concurrent_uploads_total=4\nmax_concurrent_downloads_total=5\n"
                 "max_upload_rate_kib_s_total=27\nmax_download_rate_kib_s_total=29\n";
    auto parsed = config::detail::parseConfiguration(input);
    BOOST_REQUIRE(parsed);
    auto encoded = config::detail::serializeConfiguration(parsed.value());
    BOOST_REQUIRE(encoded);
    auto decoded = config::detail::parseConfiguration(encoded.value(), true);
    BOOST_REQUIRE(decoded);
    BOOST_CHECK(config::detail::sameConfiguration(parsed.value(), decoded.value()));
    BOOST_CHECK_EQUAL(decoded.value().transferPolicy.totalRates.upload.value(), 27);
    BOOST_CHECK_EQUAL(decoded.value().transferPolicy.totalRates.download.value(), 29);
    Fixture fixture;
    fixture.write(encoded.value());
    auto loaded = fixture.loader->load(*fixture.lease);
    BOOST_REQUIRE(loaded);
    BOOST_CHECK(config::detail::sameConfiguration(parsed.value(), loaded.value()));
    auto restored = config::loadExplicitInstanceConfiguration(fixture.path());
    BOOST_REQUIRE(restored);
    BOOST_CHECK(config::detail::sameConfiguration(parsed.value(), restored.value()));
    fixture.write(input);
    BOOST_CHECK(!config::loadExplicitInstanceConfiguration(fixture.path()));
}

// 普通加载允许缺项，初始化续作必须能证明八项设置完整写出。
BOOST_AUTO_TEST_CASE(sharing_settings_exact_limits_and_roundtrip) {
    const std::string prefix = enabled + "[sharing]\n";
    auto defaults = config::detail::parseConfiguration(enabled);
    BOOST_REQUIRE(defaults);
    auto text = config::detail::serializeConfiguration(defaults.value());
    BOOST_REQUIRE(text);
    std::string settings;
    struct Field {
        const char* key;
        int initial;
        int maximum;
    };
    for (auto field : { Field{ "default_expiration_days", 7, 3650 }, Field{ "max_expiration_days", 365, 3650 }, Field{ "max_active_shares_per_user", 1000, 100000 }, Field{ "max_active_shares_total", 10000, 1000000 }, Field{ "share_history_retention_days", 30, 3650 }, Field{ "access_session_lifetime_minutes", 120, 10080 }, Field{ "max_concurrent_anonymous_downloads", 3, 16 }, Field{ "max_anonymous_download_rate_kib_s", 1024, 1048576 } }) {
        auto name = std::string(field.key) + " = ";
        BOOST_CHECK(text.value().find(name + std::to_string(field.initial) + "\n") != std::string::npos);
        for (auto bad : { std::string("0"), std::to_string(field.maximum + 1), std::string("true"), std::string("1.0"), std::string("\"1\"") }) BOOST_CHECK(!config::detail::parseConfiguration(prefix + name + bad));
        settings += name + std::to_string(field.maximum) + "\n";
    }
    auto max = config::detail::parseConfiguration(prefix + settings);
    BOOST_REQUIRE(max);
    auto encoded = config::detail::serializeConfiguration(max.value());
    BOOST_REQUIRE(encoded);
    auto again = config::detail::parseConfiguration(encoded.value(), true, true);
    BOOST_REQUIRE(again);
    BOOST_CHECK(config::detail::sameConfiguration(max.value(), again.value()));
    BOOST_CHECK(!config::detail::sameConfiguration(max.value(), defaults.value()));
    BOOST_CHECK(!config::detail::parseConfiguration(encoded.value().substr(0, encoded.value().find("max_active_shares_total")), true, true));
    BOOST_CHECK(config::detail::parseConfiguration(prefix + "max_active_shares_total=1"));
    for (auto bad : { "unknown=5", "default_expiration_days=2\nmax_expiration_days=1", "max_active_shares_total=1\nmax_active_shares_total=2" }) BOOST_CHECK(!config::detail::parseConfiguration(prefix + bad));
}

// 手写配置允许逐项省略，封存配置必须能完整重放两种登录共用的策略。
BOOST_AUTO_TEST_CASE(session_policy_defaults_limits_and_restore) {
    const std::string prefix = enabled + "[sessions]\n";
    for (const auto& text : { std::string(enabled), prefix, prefix + "lifetime_days=7", prefix + "max_active_per_user=32" }) {
        auto parsed = config::detail::parseConfiguration(text);
        BOOST_REQUIRE(parsed);
        BOOST_CHECK_EQUAL(parsed.value().sessions.lifetimeDays.value(), 7);
        BOOST_CHECK_EQUAL(parsed.value().sessions.maxActivePerUser.value(), 32);
    }
    for (auto key : { "lifetime_days", "max_active_per_user" }) {
        for (auto value : std::vector<std::string>{ "-1", "0", "1.0", "'1'", "false", "[]", "1\n" + std::string(key) + "=2" })
            BOOST_CHECK(!config::detail::parseConfiguration(prefix + key + "=" + value));
    }
    for (auto invalid : { "lifetime_days=366", "max_active_per_user=129", "unknown=1" })
        BOOST_CHECK(!config::detail::parseConfiguration(prefix + invalid));
    BOOST_CHECK(!config::detail::parseConfiguration(enabled + "sessions=1\n"));
    Fixture f;
    for (auto fields : { "lifetime_days=1\nmax_active_per_user=1", "lifetime_days=365\nmax_active_per_user=128" }) {
        auto parsed = config::detail::parseConfiguration(prefix + fields);
        BOOST_REQUIRE(parsed);
        auto full = config::detail::serializeConfiguration(parsed.value()).value();
        auto roundtrip = config::detail::parseConfiguration(full, true, true);
        BOOST_REQUIRE(roundtrip);
        BOOST_CHECK(config::detail::sameConfiguration(parsed.value(), roundtrip.value()));
        auto section = full.find("[sessions]");
        BOOST_REQUIRE(section != full.npos);
        auto base = full.substr(0, section) + full.substr(full.find("[sharing]"));
        struct Partial {
            const char* text;
            int days;
            int maximum;
        };
        for (auto [suffix, days, maximum] : { Partial{ "", 7, 32 }, Partial{ "[sessions]\nlifetime_days=9\n", 9, 32 }, Partial{ "[sessions]\nmax_active_per_user=4\n", 7, 4 } }) {
            f.write(base + suffix);
            auto restored = config::loadExplicitContentConfiguration(f.path());
            BOOST_REQUIRE(restored);
            BOOST_CHECK_EQUAL(restored.value().sessions.lifetimeDays.value(), days);
            BOOST_CHECK_EQUAL(restored.value().sessions.maxActivePerUser.value(), maximum);
            BOOST_CHECK(!config::detail::parseConfiguration(base + suffix, true, true));
        }
    }
}

// 恢复入参可省略分享项，封存副本和初始化续作则须拒绝同样的缺项。
BOOST_AUTO_TEST_CASE(restore_accepts_optional_sharing) {
    Fixture f;
    auto initial = config::detail::parseConfiguration(enabled);
    BOOST_REQUIRE(initial);
    auto serialized = config::detail::serializeConfiguration(initial.value());
    BOOST_REQUIRE(serialized);
    const auto& full = serialized.value();
    const auto section = full.find("[sharing]");
    BOOST_REQUIRE(section != std::string::npos);
    const auto base = full.substr(0, section);
    f.write(base);
    auto defaults = config::loadExplicitContentConfiguration(f.path());
    BOOST_REQUIRE(defaults);
    BOOST_CHECK(config::detail::sameConfiguration(defaults.value(), initial.value()));
    BOOST_CHECK(!config::detail::parseConfiguration(base, true, true));
    const auto partial = base + "[sharing]\ndefault_expiration_days=3\n";
    f.write(partial);
    auto overridden = config::loadExplicitContentConfiguration(f.path());
    BOOST_REQUIRE(overridden);
    BOOST_CHECK_EQUAL(overridden.value().sharing.defaultExpirationDays.value(), 3);
    BOOST_CHECK_EQUAL(overridden.value().sharing.maxExpirationDays.value(), 365);
    BOOST_CHECK(!config::detail::parseConfiguration(partial, true, true));
    for (const auto& invalid : { full.substr(full.find('\n') + 1), base.substr(0, base.find("[content]")),
                                 partial + "unknown=1", partial + "max_expiration_days=2",
                                 partial + "default_expiration_days=3" }) {
        f.write(invalid);
        BOOST_CHECK(!config::loadExplicitContentConfiguration(f.path()));
    }
}
