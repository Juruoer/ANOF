// 核对本地管理命令的真实进程输出与退出状态。

#define BOOST_TEST_MODULE LocalCommandProcess
#include <anof/application/maintenance/Initialization.h>
#include <anof/infrastructure/persistence/sqlite/SqliteContent.h>
#include <anof/infrastructure/system/LinuxInstanceLock.h>
#include <anof/runtime/InstanceInitialization.h>
#include <anof/runtime/InstancePasswordPolicy.h>
#include <tests/integration/LocalCommandProcess.h>
#include <tests/integration/TestContentKey.h>
using namespace anof::testing::cli;
namespace {
constexpr const char* password = "fixture-secret-password";
void initialize(const std::filesystem::path& root, const std::filesystem::path& key) {
    std::vector<std::string> args{ "init",
                                   "--root",
                                   root.string(),
                                   "--admin-login",
                                   "admin",
                                   "--admin-display-name",
                                   "Administrator",
                                   "--development-http",
                                   "--content-budget-bytes",
                                   "1048576",
                                   "--disk-safety-min-bytes",
                                   "12345",
                                   "--disk-safety-percent",
                                   "17",
                                   "--private-bytes",
                                   "1099511627776",
                                   "--private-nodes",
                                   "4",
                                   "--public-bytes",
                                   "1099511627776",
                                   "--public-nodes",
                                   "10",
                                   "--contribution-bytes",
                                   "1099511627776",
                                   "--contribution-nodes",
                                   "10" };
    if (!key.empty()) args.insert(args.end(), { "--content-key-file", key.string() });
    Process p(std::move(args), true);
    p.input("Administrator password: ", password);
    p.input("Confirm password: ", password);
    p.finish(0);
    BOOST_CHECK(p.out.find("ANOF_INITIALIZED") != std::string::npos);
    BOOST_CHECK(p.tty.find(password) == std::string::npos);
    BOOST_CHECK_EQUAL(jsonFile(root / ".anof/instance.json")["format_version"].get<int>(), anof::InitializationIdentity::formatVersion);
    {
        namespace infra = anof::infrastructure;
        const auto marker = jsonFile(root / ".anof/instance.json");
        BOOST_CHECK_EQUAL(marker.at("key_id").is_null(), key.empty());
        auto instance = anof::runtime::prepareContentInstance(root);
        BOOST_REQUIRE(instance);
        const auto& config = instance.value().configuration;
        BOOST_CHECK_EQUAL(config.diskSafety.minimum.value(), 12345);
        BOOST_CHECK_EQUAL(config.diskSafety.percent.value(), 17);
        BOOST_CHECK(config.content.keyFile == key);
        auto store = infra::sqlite::openSqliteContentStore(*instance.value().lease, *instance.value().protection,
                                                           { anof::runtime::instancePasswordPolicy().verification, {} });
        BOOST_REQUIRE(store);
        auto read = store.value()->beginTransferRead();
        BOOST_REQUIRE(read);
        auto storage = read.value()->storage().get();
        BOOST_REQUIRE(storage);
        BOOST_CHECK_EQUAL(storage.value().budget.value(), 1048576);
        BOOST_CHECK_EQUAL(storage.value().reserved.value(), 0);
        BOOST_CHECK_EQUAL(storage.value().retained.value(), 0);
    }
}
}  // namespace

// 初始化后重新读取配置核对指定的限制。
BOOST_AUTO_TEST_CASE(init_persists_requested_limits) {
    Temp temp;
    const auto root = temp.path / "instance";
    BOOST_REQUIRE_EQUAL(::mkdir(root.c_str(), 0700), 0);
    initialize(root, {});
    TestKey secret(true);
    const auto encrypted = temp.path / "encrypted";
    BOOST_REQUIRE_EQUAL(::mkdir(encrypted.c_str(), 0700), 0);
    initialize(encrypted, secret.key);
}

// 缺失预算或续做时试图覆盖配置应在询问口令前拒绝。
BOOST_AUTO_TEST_CASE(init_rejects_missing_budget_and_finish_overrides_before_prompt) {
    Temp temp;
    const auto root = temp.path / "instance";
    std::filesystem::create_directory(root);
    chmod(root.c_str(), 0700);
    Process missing({ "init", "--root", root.string(), "--admin-login", "admin", "--admin-display-name", "Admin",
                      "--development-http", "--private-bytes", "0", "--private-nodes", "1", "--public-bytes", "0",
                      "--public-nodes", "1", "--contribution-bytes", "0", "--contribution-nodes", "1" },
                    true);
    missing.finish(2);
    BOOST_CHECK(missing.tty.empty());
    for (const auto* flag : { "--content-key-file", "--content-budget-bytes", "--disk-safety-min-bytes", "--disk-safety-percent" }) {
        Process rejected({ "init", "--root", root.string(), "--finish", flag, "0" }, true);
        rejected.finish(2);
        BOOST_CHECK(rejected.tty.empty());
    }
    BOOST_CHECK(std::filesystem::is_empty(root));
}

// 进程失败摘要不能暴露秘密或底层原文。
BOOST_AUTO_TEST_CASE(process_failure_summary_excludes_secrets_and_raw_messages) {
    Process process({ "--help" });
    process.finish(0);
    process.err = Json{ { "code", "OUTCOME_UNKNOWN" }, { "operation_id", "10000000-0000-4000-8000-000000000001" }, { "outcome", "unknown" }, { "message", "private message marker" }, { "artifact", "private path marker" } }.dump();
    auto diagnostic = process.failureSummary();
    BOOST_CHECK(diagnostic.find("OUTCOME_UNKNOWN") != std::string::npos);
    BOOST_CHECK(diagnostic.find("outcome=unknown") != std::string::npos);
    BOOST_CHECK(diagnostic.find("private") == std::string::npos);
    process.err = "unstructured private token marker";
    diagnostic = process.failureSummary();
    BOOST_CHECK(diagnostic.find("stderr_format=non_json") != std::string::npos);
    BOOST_CHECK(diagnostic.find("private") == std::string::npos);
    process.err.clear();
}
