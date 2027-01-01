// 用隔离的 SQLite 仓储重放启动对账，分别测量打开、对账和关闭，供外部脚本串行采集。
#include <anof/application/transfer/TransferRecovery.h>
#include <anof/infrastructure/crypto/SodiumPasswordHasher.h>
#include <anof/infrastructure/persistence/sqlite/tests/SqliteTestDriveBackend.h>
#include <anof/runtime/InstancePasswordPolicy.h>

#include <chrono>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
using namespace anof;
using namespace anof::testing;
using Timer = std::chrono::steady_clock;
constexpr UtcTime now{ std::chrono::seconds{ 1800000000 } };

/// 只有列出的维度和组合可以进入测量，防止参数错误产生无界夹具。
struct Scale {
    int members = 0, directories = 0, active = 0, history = 0, trash = 0, events = 0;
};

Scale scaleFor(const std::string& axis, int n) {
    Scale s;
    if (axis == "empty" && n == 0) return s;
    if (n < 1 || n > 10000) throw std::invalid_argument("invalid size");
    if (axis == "users" && n <= 32)
        s.members = n;
    else if (axis == "nodes")
        s.directories = n;
    else if (axis == "active" && n <= 32)
        s.active = n;
    else if (axis == "history")
        s.history = n;
    else if (axis == "trash" && n <= 1000)
        s.trash = n;
    else if (axis == "audit")
        s.events = n;
    else if (axis == "history-trash" && n <= 100) {
        s.history = n;
        s.trash = 10;
    } else if (axis == "users-active" && n <= 32) {
        s.members = n;
        s.active = 32;
    } else
        throw std::invalid_argument("invalid dimension or size");
    return s;
}

/// 各种子按类型和编号生成固定 UUID，不依赖随机源或机器时钟。
template <class Id>
Id key(int index) {
    return Id::parse("12345678-1234-4234-8234-" + std::to_string(100000000000LL + index)).value();
}
NodeCount count(int n) { return NodeCount::from(n).value(); }
ByteCount bytes(int n) { return ByteCount::from(n).value(); }

/// 历史模拟发布后永久删除。每条仍需核对节点已消失，避免同时增长文件树。
Upload upload(int index, bool completed) {
    auto deadline = makeUploadDeadline(now, {}).value();
    UploadTarget target{ key<NodeId>(1), "upload-" + std::to_string(index) };
    Upload u{ key<UploadId>(index), key<UserId>(1), key<OperationId>(index), { key<SpaceId>(1), target, FileLength::from(16).value(), {} }, target, {}, UploadState::Open, {}, {}, {}, StagingLocation::Temporary, {}, now, now, uploadExpiry(now, now, deadline).value(), {}, {}, false, false, {}, deadline, {} };
    if (completed) {
        u.state = UploadState::Completed;
        u.location = StagingLocation::Object;
        u.actualSha256 = Sha256::parse(std::string(64, 'a')).value();
        u.pendingBlobId = key<BlobId>(index);
        u.durableOffset = UploadOffset::from(16).value();
        u.resultNodeId = key<NodeId>(50000 + index);
        u.terminalAt = now;
        u.resultDeletedAt = now;
        u.forgetAfter = now + std::chrono::hours(24 * 30);
    }
    if (!validateUpload(u)) throw std::runtime_error("invalid upload seed");
    return u;
}

/// 一个公共空间和每账户一个私有空间。目录和回收成员只挂在管理员的私有树。
DriveSeed makeSeed(Scale s) {
    DriveSeed data{};
    auto& m = data.transfer.metadata;
    const auto admin = key<UserId>(1);
    const auto common = key<SpaceId>(0);
    const auto home = key<SpaceId>(1);
    const QuotaDelta limit{ bytes(1048576), count(100000) };
    m.spaces.push_back({ common, SpaceKind::Public, {}, key<NodeId>(0) });
    m.nodes.push_back({ { key<NodeId>(0), common, {}, "", admin, {}, now, now }, {}, false });
    m.quotas.push_back({ SpaceQuota{ common }, { limit, { {}, count(1) }, {} } });
    for (int i = 1; i <= 1 + s.members; ++i) {
        const auto user = key<UserId>(i);
        const auto space = key<SpaceId>(i);
        m.users.push_back({ { user, i == 1 ? UserRole::Administrator : UserRole::Member, {} }, true });
        m.spaces.push_back({ space, SpaceKind::Private, user, key<NodeId>(i) });
        m.nodes.push_back({ { key<NodeId>(i), space, {}, "", user, {}, now, now }, {}, false });
        const auto used = count(1 + (i == 1 ? s.directories + s.trash : 0));
        const auto active = i == 1 ? s.active : 0;
        m.quotas.push_back({ SpaceQuota{ space }, { limit, { {}, used }, { bytes(16 * active), count(active) } } });
        m.quotas.push_back({ PublicContributionQuota{ common, user }, { limit, { {}, count(i == 1 ? 1 : 0) }, {} } });
    }
    for (int i = 0; i < s.directories; ++i) {
        m.nodes.push_back({ { key<NodeId>(100 + i), home, key<NodeId>(1), "dir-" + std::to_string(i), admin, {}, now, now }, {}, false });
    }
    if (s.trash) {
        // 单棵浅树，区分反复展开同一条目和回收站分页本身的费用。
        const auto id = key<TrashId>(1);
        const auto root = key<NodeId>(20000);
        data.trashEntries.push_back({ id, home, root, key<NodeId>(1), "removed", NodeKind::Directory, admin, now, trashExpiry(now).value(), {}, count(s.trash), {}, admin });
        data.trashPaths.emplace_back(id, SpacePath::parse({ "removed" }).value());
        for (int i = 0; i < s.trash; ++i) {
            const auto node = key<NodeId>(20000 + i);
            std::optional<NodeId> parent;
            if (i) parent = root;
            m.nodes.push_back({ { node, home, parent, i ? "item-" + std::to_string(i) : "removed", admin, {}, now, now }, {}, true });
            data.memberships.emplace_back(node, id);
        }
    }
    data.nodeAccounting = { count(static_cast<int>(m.nodes.size())), count(s.active), {} };
    data.transfer.storage = { bytes(1048576), {}, bytes(16 * s.active), {} };
    for (int i = 0; i < s.active + s.history; ++i) data.transfer.uploads.push_back(upload(i + 1, i >= s.active));
    return data;
}

using Backend = infrastructure::sqlite::testing::SqliteTestDriveBackend;

/// 只填充历史表，同一微秒的事件共用主体，各有独立请求号。
void appendEvents(Backend& backend, int n) {
    if (!n) return;
    auto store = backend.connect().value();
    auto tx = store->beginWrite().value();
    for (int i = 1; i <= n; ++i) {
        if (!tx->identityAudit().append({ key<RequestId>(i), now, DisplayNameChanged{ key<UserId>(1) } }))
            throw std::runtime_error("audit seed failed");
    }
    if (!tx->commit()) throw std::runtime_error("audit seed commit failed");
}

auto micros(Timer::time_point start, Timer::time_point end) {
    return std::chrono::duration_cast<std::chrono::microseconds>(end - start).count();
}

/// 与服务相同的计算策略，单独报告验证，不把散列生成或数据库操作混入验密。
void password() {
    auto hasher = infrastructure::crypto::makeSodiumPasswordHasher(runtime::instancePasswordPolicy()).value();
    auto value = PasswordInput::parse("probe-fixture-password").value();
    auto hash = hasher->hash(value).value();
    for (int i = 0; i < 22; ++i) {
        const auto start = Timer::now();
        if (!hasher->verify(value, hash).value()) throw std::runtime_error("verification failed");
        std::cout << micros(start, Timer::now()) << '\n';
    }
}
}  // namespace

// 每次开新连接。只有只读对账成功才写出一行，任何错误终止该样本。
int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string(argv[1]) == "password") {
            password();
            return 0;
        }
        if (argc != 4) throw std::invalid_argument("expected axis size repetitions");
        auto scale = scaleFor(argv[1], std::stoi(argv[2]));
        const int rounds = std::stoi(argv[3]);
        if (rounds < 1 || rounds > 22) throw std::invalid_argument("invalid repetitions");
        const auto start = Timer::now();
        Backend backend;
        if (!backend.reset(makeSeed(scale))) throw std::runtime_error("seed failed");
        appendEvents(backend, scale.events);
        const auto setup = micros(start, Timer::now());
        const auto path = backend.databasePath();
        const auto wal = path.string() + "-wal";
        for (int i = 0; i < rounds; ++i) {
            const auto walSize = std::filesystem::exists(wal) ? std::filesystem::file_size(wal) : 0;
            const auto begin = Timer::now();
            auto store = backend.connect().value();
            const auto opened = Timer::now();
            if (!auditTransferMetadata(*store, now)) throw std::runtime_error("recovery rejected seed");
            const auto end = Timer::now();
            store.reset();
            const auto closed = Timer::now();
            std::cout << setup << ' ' << std::filesystem::file_size(path) << ' ' << walSize << ' ' << micros(begin, opened) << ' '
                      << micros(opened, end) << ' ' << micros(end, closed) << '\n';
        }
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
