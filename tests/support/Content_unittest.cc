// 验证内容检查点、物理计量、维护证据和追加提交后清理尾槽的约束。

#define BOOST_TEST_MODULE ContentContract
#include <anof/domain/transfer/ContentEncoding.h>
#include <tests/support/ContentFixture.h>

#include <boost/test/unit_test.hpp>

using namespace anof;
using namespace anof::test;
namespace {
constexpr auto cipher = ContentFormat::XChaCha20Poly1305V1;
ByteCount bytes(std::int64_t n) { return ByteCount::from(n).value(); }
UploadOffset offset(std::int64_t n) { return UploadOffset::from(n).value(); }
Sha256 digest() { return Sha256::parse(std::string(64, 'a')).value(); }
template <typename T>
T id() { return T::parse("00112233-4455-6677-8899-aabbccddeeff").value(); }
}  // namespace

// 同一份已同步数据在提交成功和未提交时对应不同的有效前缀。
BOOST_AUTO_TEST_CASE(prefix_checkpoint_and_two_commit_outcomes) {
    ContentFixture f;
    const auto prefix = contentPrefix(f.point.content);
    BOOST_REQUIRE(prefix);
    BOOST_CHECK_EQUAL(Sha256(prefix.value()).toString(), "414e4f46454e430100112233445566778899aabbccddeeff2900000000000000");
    BOOST_REQUIRE(f.commit(f.candidate(17, TailSlot::A, 1)));
    BOOST_CHECK_EQUAL(contentLayout(f.point).value().tailBytes.value(), 57);
    auto pending = f.candidate(40, TailSlot::B, 2);
    auto old = f;
    BOOST_CHECK(!f.commit(f.candidate(40, TailSlot::A, 2)));
    BOOST_REQUIRE(f.commit(pending));
    BOOST_CHECK(!f.commit(pending));
    BOOST_CHECK_EQUAL(contentLayout(f.point).value().tailBytes.value(), 80);
    BOOST_CHECK_EQUAL(old.point.confirmed.value(), 17);
    BOOST_REQUIRE(old.commit(old.candidate(40, TailSlot::B, 3)));
    BOOST_CHECK(old.versions != f.versions);
    BOOST_REQUIRE(f.commit(f.candidate(41, TailSlot::None, 4)));
    BOOST_CHECK_EQUAL(contentLayout(f.point).value().mainBytes.value(), 185);
    f.point.seal = digest();
    BOOST_CHECK_EQUAL(contentLayout(f.point).value().mainBytes.value(), 257);
    f.point.slot = TailSlot::A;
    BOOST_CHECK(!contentLayout(f.point));
    old.point.seal = digest();
    BOOST_CHECK(!contentLayout(old.point));
}

// 限制追加和范围读取涉及的版本窗口，包括非对齐的首尾块。
BOOST_AUTO_TEST_CASE(patch_and_range_windows_are_bounded) {
    ContentFixture f(sampleContent(kMaxFileBytes));
    BOOST_REQUIRE(f.commit(f.candidate(1, TailSlot::A, 1)));
    auto p = f.candidate(kMaxPatchBytes + 1, TailSlot::B, 2);
    BOOST_CHECK_EQUAL(p.changed.versions.size(), 257U);
    auto invalid = p;
    invalid.changed.versions.pop_back();
    BOOST_CHECK(!f.commit(invalid));
    invalid = p;
    invalid.changed.id = ContentId::parse("00112233-4455-6677-8899-aabbccddee00").value();
    BOOST_CHECK(!f.commit(invalid));
    invalid = p;
    invalid.changed.first = 1;
    BOOST_CHECK(!f.commit(invalid));
    BOOST_CHECK(!f.commit(f.candidate(kMaxPatchBytes + 2, TailSlot::B, 4)));
    BOOST_REQUIRE(f.commit(p));
    BOOST_CHECK_EQUAL(contentRange(f.point, offset(1), kTransferBlockBytes).value().count, 3U);
    BOOST_CHECK(!contentRange(f.point, offset(INT64_MAX), 1));
    BOOST_CHECK(!contentRange(f.point, {}, SIZE_MAX));
    BOOST_CHECK(!contentRange(f.point, f.point.confirmed, 1));
    auto unchanged = f.versions.front();
    BOOST_REQUIRE(f.commit(f.candidate(kMaxPatchBytes + 2, TailSlot::A, 5)));
    BOOST_CHECK(unchanged == f.versions.front());
    BOOST_CHECK_EQUAL(f.versions.size(), 257U);
    ContentCheckpoint end{ f.point.content, offset(kMaxFileBytes), TailSlot::None, digest() };
    auto last = contentRange(end, offset(kMaxFileBytes - 1), 1);
    BOOST_REQUIRE(last);
    BOOST_CHECK_EQUAL(last.value().first, 33554431);
    BOOST_CHECK_EQUAL(last.value().count, 1U);
    BOOST_CHECK(!contentBlockPosition(end.content, 33554432));
    BOOST_CHECK_EQUAL(contentBlockPosition(end.content, 33554431).value().value() + 32808 + 72, 1100853805232LL);
    ContentFixture plain(sampleContent(41, ContentFormat::Plain));
    BOOST_REQUIRE(plain.commit(plain.candidate(17, TailSlot::None, 1)));
    BOOST_CHECK_EQUAL(contentRange(plain.point, {}, 17).value().count, 0U);
    BOOST_CHECK(!contentPrefix(plain.point.content));
}
// 实例预留要覆盖存储开销，不能直接套用成员的原文额度。
BOOST_AUTO_TEST_CASE(physical_reservation_is_distinct_from_logical_quota) {
    struct Example {
        std::int64_t n, file, index, reserved;
    };
    for (auto row : { Example{ 0, 176, 0, 176 }, Example{ 1, 217, 24, 241 }, Example{ 32768, 32984, 24, 65815 },
                      Example{ 32769, 33025, 48, 65880 }, Example{ kMaxFileBytes, 1100853805232LL, 805306368, 1101659144407LL } }) {
        auto content = sampleContent(row.n);
        auto c = contentCharge(cipher, content.length).value();
        BOOST_CHECK_EQUAL(c.file.value(), row.file);
        BOOST_CHECK_EQUAL(c.index.value(), row.index);
        BOOST_CHECK_EQUAL(c.reservation.value(), row.reserved);
        BOOST_CHECK_EQUAL(contentCharge(ContentFormat::Plain, content.length).value().reservation.value(), row.n);
        ContentStorageFixture storage;
        storage.state.budget = bytes(row.reserved - 1);
        BOOST_CHECK(!storage.reserve(c.reservation));
        storage.state.budget = c.reservation;
        BOOST_REQUIRE(storage.reserve(c.reservation));
        BOOST_REQUIRE(publishContentReservation(storage, content));
        BOOST_CHECK_EQUAL(storage.state.reserved.value(), 0);
        BOOST_CHECK_EQUAL(storage.state.retained.value(), row.file + row.index);
        BOOST_CHECK(!publishContentReservation(storage, content));
        BOOST_CHECK(requireContentCapacity(bytes(row.reserved + 3), bytes(1), c.reservation, bytes(2)));
        BOOST_CHECK(!requireContentCapacity(bytes(INT64_MAX), bytes(INT64_MAX), c.reservation, {}));
    }
    BOOST_CHECK(!FileLength::from(kMaxFileBytes + 1));
    BOOST_CHECK(!contentCharge(static_cast<ContentFormat>(9), {}));
}

// 备份清单和异常对象的证据必须符合内容绑定。
BOOST_AUTO_TEST_CASE(binding_manifest_and_damaged_objects) {
    ContentBinding binding{ cipher, digest() };
    BOOST_REQUIRE(binding.valid());
    const auto c = sampleContent(1);
    Blob blob{ id<BlobId>(), c.length, digest(), cipher, c.id };
    BackupContent object{ blob, { bytes(217), digest() } };
    BackupManifest m{ kContentBackupFormat, "sqlite", "test", kContentSchemaVersion, kContentInstanceFormat, id<BackupId>(), id<InstanceId>(), {}, { bytes(4096), digest() }, { bytes(64), digest() }, { { bytes(200), digest() }, NodeCount::from(1).value(), bytes(1) }, {}, binding, bytes(217), bytes(24) };
    ContentIndexValidator index(binding);
    BOOST_REQUIRE(index.append(object));
    BOOST_CHECK(!index.append(object));
    BOOST_REQUIRE(index.finish(m));
    BOOST_CHECK(validateBackupManifest(m));
    m.physicalBytes = bytes(1);
    BOOST_CHECK(!validateBackupManifest(m));
    BOOST_CHECK(!index.finish(m));
    m.physicalBytes = bytes(217);
    m.content.keyId.reset();
    BOOST_CHECK(!validateContentManifest(m));
    BlobRecord row{ blob, BlobState::Available, {}, {}, {}, {}, {}, bytes(241), {} };
    BOOST_CHECK(validateBlobRecord(row));
    row.chargedBytes = bytes(1);
    BOOST_CHECK(!validateBlobRecord(row));
    row.state = BlobState::Unavailable;
    row.unavailable = UnavailableEvidence{ UnavailableReason::Length, FileEvidence{ 1, 2, bytes(300), 3, 4 }, {} };
    row.chargedBytes = bytes(324);
    BOOST_CHECK(validateBlobRecord(row));
    row.unavailable->file->size = bytes(INT64_MAX);
    BOOST_CHECK(!validateBlobRecord(row));
}
// 修复证据须对应当前确认点和正在使用的尾槽。
BOOST_AUTO_TEST_CASE(repair_requires_matching_checkpoint_and_active_slot) {
    ContentFixture f;
    BOOST_REQUIRE(f.commit(f.candidate(17, TailSlot::A, 1)));
    FileEvidence main{ 1, 2, bytes(104), 3, 4 }, a{ 1, 3, bytes(57), 3, 4 }, b{ 1, 4, bytes(80), 3, 4 };
    TruncateUnconfirmedTail tail{ id<UploadId>(), f.generation, offset(17), main, f.point, digest(), a, b };
    MaintenancePlan p{ id<MaintenancePlanId>(), id<InstanceId>(), kContentSchemaVersion, kContentInstanceFormat, kContentPlanFormat, { digest(), digest() }, InspectionMode::Full, {}, { { id<MaintenanceActionId>(), tail, digest() } } };
    p.inspection.content = { cipher, digest() };
    BOOST_REQUIRE(validateContentPlan(p));
    BOOST_CHECK(validateMaintenancePlan(p));
    auto& t = std::get<TruncateUnconfirmedTail>(p.actions.front().payload);
    MaintenanceEvidenceBinding binding{ p.instance, id<MaintenanceRunId>(), p.id, digest(), p.actions.front().id, {} };
    MaintenanceActionEvidence result{ binding, MaintenanceEvidenceQuality::Durable, { { t.id, main, {} } }, digest() };
    BOOST_CHECK(validateMaintenanceEvidence(binding, p.actions.front(), result));
    result.files.front().file->size = bytes(17);
    BOOST_CHECK(!validateMaintenanceEvidence(binding, p.actions.front(), result));
    t.slotB.reset();
    BOOST_CHECK(!validateMaintenancePlan(p));
    BOOST_CHECK(!validateContentPlan(p));
    t.slotB = b;
    t.slotA.reset();
    BOOST_CHECK(!validateContentPlan(p));
    t.slotA = a;
    t.versionDigest.reset();
    BOOST_CHECK(!validateContentPlan(p));
}

// 仅接受绑定一致的实例，解锁前必须先销毁内容保护对象。
BOOST_AUTO_TEST_CASE(open_requires_a_matching_binding_and_destroys_protection_before_unlock) {
    ContentKeysFixture keys;
    InstanceConfiguration config;
    config.content = { cipher, "/example/keys/content" };
    auto open = [&] {
        keys.events.clear();
        return protectInstance(std::make_unique<ContentLeaseFixture>(keys.events), config, keys, keys, { "/backup" });
    };
    BOOST_CHECK(std::get<ContentError>(open()) == ContentError::BindingMismatch);
    BOOST_CHECK_EQUAL(keys.events, "L");
    keys.stored = { cipher, digest() };
    keys.actual = { cipher, Sha256::parse(std::string(64, 'b')).value() };
    BOOST_CHECK(std::get<ContentError>(open()) == ContentError::BindingMismatch);
    BOOST_CHECK_EQUAL(keys.events, "KL");
    keys.returnNull = true;
    BOOST_CHECK(std::get<ContentError>(open()) == ContentError::BindingMismatch);
    BOOST_CHECK_EQUAL(keys.events, "L");
    keys.returnNull = false;
    keys.actual = keys.stored;
    {
        auto held = open();
        BOOST_REQUIRE(std::holds_alternative<ProtectedInstance>(held));
        BOOST_CHECK(keys.events.empty());
    }
    BOOST_CHECK_EQUAL(keys.events, "KL");
    config.content.keyFile = "/backup/key";
    BOOST_CHECK(std::get<ContentError>(open()) == ContentError::InvalidKeyFile);
    config.content.keyFile = "/example/instance/key";
    BOOST_CHECK(std::get<ContentError>(open()) == ContentError::InvalidKeyFile);
    config.content = {};
    keys.stored = keys.actual = {};
    BOOST_CHECK(std::holds_alternative<ProtectedInstance>(open()));
}

// 每类记录的认证数据都要绑定用途、位置和实际长度。
BOOST_AUTO_TEST_CASE(authenticated_fields_bind_purpose_position_and_actual_length) {
    const auto content = sampleContent(32769);
    auto full = contentAssociatedData(content, ContentRecord::Main, 0, 32768);
    BOOST_REQUIRE(full);
    BOOST_CHECK(full.value()[32] == 3 && full.value()[41] == 0 && full.value()[42] == 128);
    auto last = contentAssociatedData(content, ContentRecord::Main, 1, 1);
    BOOST_REQUIRE(last);
    BOOST_CHECK(last.value()[33] == 1 && last.value()[41] == 1);
    BOOST_CHECK(!contentAssociatedData(content, ContentRecord::Tail, 1, 1));
    BOOST_CHECK(contentAssociatedData(content, ContentRecord::Tail, 0, 32767));
    BOOST_CHECK(!contentAssociatedData(content, ContentRecord::Main, INT64_MAX, 1));
    BOOST_CHECK(!contentAssociatedData(content, ContentRecord::Envelope, 1, 32));
    BOOST_CHECK(!contentAssociatedData(content, ContentRecord::Seal, 1, 32));
    auto empty = sampleContent(0);
    BOOST_CHECK(contentAssociatedData(empty, ContentRecord::Seal, 0, 32));
    BOOST_CHECK(contentAssociatedData(empty, ContentRecord::Envelope, 0, 32));
    BOOST_CHECK(!contentAssociatedData(empty, ContentRecord::Main, 0, 1));
}

// 追加确认后只回收旧尾槽，无需重读已完成的前缀。
BOOST_AUTO_TEST_CASE(committed_append_rotates_only_the_old_tail_without_reading_the_prefix) {
    ContentFixture db(sampleContent(100000));
    const auto upload = id<UploadId>();
    // 主文件有 104 字节文件头和两条 32768 + 40 字节的整块记录。
    // 尾槽另计 40 字节封装，所以续写一字节后，两个槽分别占 41 和 42 字节。
    FileEvidence main{ 1, 1, bytes(65720), 1, 2 };
    FileEvidence a{ 1, 2, bytes(41), 3, 4 }, b{ 1, 3, bytes(42), 5, 6 };
    auto append = [&](std::int64_t end, TailSlot next, ContentObservation observation) {
        auto change = db.candidate(end, next, static_cast<std::uint8_t>(end));
        AppendCleanupFixture file(upload, db.point, change, observation);
        ContentFile& handle = file;
        auto synced = handle.syncPatch(db.generation);
        BOOST_REQUIRE(std::holds_alternative<ContentPatch>(synced));
        const auto old = db.point.slot;
        BOOST_REQUIRE(db.commit(std::get<ContentPatch>(synced)));
        CommittedContentPatch receipt{ upload, db.generation, db.point, change.changed };
        auto& writer = dynamic_cast<ContentAppendFile&>(handle);
        BOOST_REQUIRE(std::holds_alternative<std::monostate>(writer.finishCommittedPatch(receipt)));
        BOOST_CHECK(std::holds_alternative<ContentError>(writer.finishCommittedPatch(receipt)));
        BOOST_CHECK_EQUAL(file.reads, 0U);
        BOOST_CHECK_EQUAL(file.unlinks, old == TailSlot::None ? 0U : 1U);
        BOOST_CHECK_EQUAL(file.directorySyncs, file.unlinks);
        BOOST_CHECK(file.current.slotA.has_value() == (next == TailSlot::A));
        BOOST_CHECK(file.current.slotB.has_value() == (next == TailSlot::B));
    };
    append(65537, TailSlot::A, { main, a, {} });
    append(65538, TailSlot::B, { main, a, b });
    a = { 1, 4, bytes(43), 7, 8 };
    append(65539, TailSlot::A, { main, a, b });
    main.size = bytes(98528);
    // 对齐到第三块末尾时不再需要尾槽。随后再写一个字节，应从 A 槽重新开始。
    append(98304, TailSlot::None, { main, a, {} });
    b = { 1, 5, bytes(41), 9, 10 };
    append(98305, TailSlot::A, { main, b, {} });
    main.size = bytes(100264);
    append(100000, TailSlot::None, { main, b, {} });
    db = ContentFixture(sampleContent(41, ContentFormat::Plain));
    append(41, TailSlot::None, { { 1, 6, bytes(41), 11, 12 } });
}

// 回执只能用于同步时的原句柄，文件证据改变后不得清理。
BOOST_AUTO_TEST_CASE(cleanup_is_bound_to_the_synced_handle_receipt_and_physical_evidence) {
    ContentFixture db;
    BOOST_REQUIRE(db.commit(db.candidate(17, TailSlot::A, 1)));
    const auto upload = id<UploadId>();
    auto before = db.point;
    auto change = db.candidate(40, TailSlot::B, 2);
    BOOST_REQUIRE(db.commit(change));
    ContentObservation synced{ { 1, 1, bytes(104), 1, 2 }, FileEvidence{ 1, 2, bytes(57), 3, 4 }, FileEvidence{ 1, 3, bytes(80), 5, 6 } };
    CommittedContentPatch receipt{ upload, db.generation, db.point, change.changed };
    // 每种破坏都用新句柄，避免前一次失败已消耗清理机会，导致后面的检查无条件被拒绝。
    auto reject = [&](auto corrupt) {
        AppendCleanupFixture file(upload, before, change, synced);
        BOOST_REQUIRE(std::holds_alternative<ContentPatch>(file.syncPatch(change.expected)));
        auto bad = receipt;
        corrupt(bad, file.current);
        BOOST_CHECK(std::holds_alternative<ContentError>(file.finishCommittedPatch(bad)));
        BOOST_CHECK(std::holds_alternative<ContentError>(file.finishCommittedPatch(receipt)));
        BOOST_CHECK_EQUAL(file.unlinks + file.directorySyncs, 0U);
    };
    reject([](auto& r, auto&) { r.upload = UploadId::parse("00112233-4455-6677-8899-aabbccddee00").value(); });
    reject([&](auto& r, auto&) { r.generation = change.expected; });
    reject([](auto& r, auto&) { r.point.confirmed = offset(39); });
    reject([](auto& r, auto&) { r.point.slot = TailSlot::A; });
    reject([](auto& r, auto&) { r.point.content.length = FileLength::from(42).value(); });
    reject([](auto& r, auto&) { r.point.seal = digest(); });
    reject([](auto& r, auto&) { r.changed.first = 1; });
    reject([](auto& r, auto&) { r.changed.versions.front()[0] ^= 1; });
    reject([](auto&, auto& now) { now.main.size = bytes(105); });
    reject([](auto&, auto& now) { now.slotA->inode = 5; });
    reject([](auto&, auto& now) { ++now.slotB->ctimeNs; });
    reject([](auto&, auto& now) { now.slotB.reset(); });
    AppendCleanupFixture file(upload, before, change, synced);
    BOOST_CHECK(std::holds_alternative<ContentError>(file.finishCommittedPatch(receipt)));
    BOOST_REQUIRE(std::holds_alternative<ContentPatch>(file.syncPatch(change.expected)));
    file.failDirectorySync = true;
    BOOST_CHECK(std::get<ContentError>(file.finishCommittedPatch(receipt)) == ContentError::UnknownEffect);
    BOOST_CHECK(!file.current.slotA && file.current.slotB);
    BOOST_CHECK_EQUAL(db.point.confirmed.value(), 40);
    BOOST_CHECK(std::holds_alternative<ContentError>(file.finishCommittedPatch(receipt)));
    BOOST_CHECK_EQUAL(file.unlinks, 1U);
}
