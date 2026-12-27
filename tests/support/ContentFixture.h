// 为内容契约提供检查点、计费与追加完成的受控实现。

#pragma once
#include <anof/application/ports/ContentMaintenance.h>
#include <anof/application/ports/ContentPatchCleanup.h>

namespace anof::test {
/// 构造指定长度和格式的内容描述。
inline ContentDescriptor sampleContent(std::int64_t size = 41, ContentFormat format = ContentFormat::XChaCha20Poly1305V1) {
    return { ContentId::parse("00112233-4455-6677-8899-aabbccddeeff").value(), format, FileLength::from(size).value() };
}

/// 仅模拟公开版本证据和提交选择，不执行加密或磁盘操作。
class ContentFixture {
public:
    explicit ContentFixture(ContentDescriptor content = sampleContent()) : point{ content, {}, TailSlot::None } {}
    ContentCheckpoint point;
    UploadGeneration generation;
    std::vector<BlockVersion> versions;

    /// 准备本次写入的候选状态。
    ContentPatch candidate(std::int64_t end, TailSlot slot, std::uint8_t marker) const {
        const auto first = point.confirmed.value() / kContentBlockBytes;
        const auto last = end / kContentBlockBytes + (end % kContentBlockBytes != 0);
        VersionWindow delta{ point.content.id, 0, {} };
        if (point.content.format != ContentFormat::Plain && last > first && last - first <= static_cast<std::int64_t>(kContentWindowLimit)) {
            delta.first = first;
            for (auto i = first; i < last; ++i) {
                BlockVersion version{};
                version[0] = marker;
                version[1] = static_cast<std::uint8_t>(i);
                version[2] = static_cast<std::uint8_t>(i >> 8);
                delta.versions.push_back(version);
            }
        }
        return { generation, point.confirmed, UploadOffset::from(end).value(), slot, std::move(delta) };
    }

    /// 将候选变更确认为下一步可见的状态。
    Result<void> commit(const ContentPatch& patch) {
        auto updated = confirmContentPatch(point, generation, patch);
        if (!updated) return updated.error();
        auto next = generation.add(1);
        if (!next || versions.size() != static_cast<std::size_t>(contentLayout(point).value().versions))
            return ErrorCode::IntegrityError;
        versions.resize(static_cast<std::size_t>(patch.changed.first));
        versions.insert(versions.end(), patch.changed.versions.begin(), patch.changed.versions.end());
        point = updated.value();
        generation = next.value();
        return {};
    }
};

/// 独立模拟内容操作所需的存储预算。
class ContentStorageFixture final : public StorageRepository {
public:
    StorageSnapshot state{};
    Result<StorageSnapshot> get() override { return state; }
    Result<StorageSnapshot> setBudget(Revision expected, ByteCount budget) override {
        auto updated = setStorageBudget(state, expected, budget);
        if (updated) state = updated.value();
        return updated;
    }
    Result<void> reserve(ByteCount value) override { return apply(reserveStorage(state, value)); }
    Result<void> releaseReservation(ByteCount value) override { return apply(releaseStorage(state, value)); }
    Result<void> publishReservation(ByteCount value) override { return apply(publishStorage(state, value)); }

private:
    Result<void> apply(Result<StorageSnapshot> result) {
        if (!result) return result.error();
        state = result.value();
        return {};
    }
};
}  // namespace anof::test

namespace anof::test {
/// 只持有公开绑定。借用 events 的测试必须让它活到最后一个句柄析构。
class ContentLeaseFixture final : public InstanceLease {
public:
    explicit ContentLeaseFixture(std::string& events) : events_(events) {}
    ~ContentLeaseFixture() override { events_ += 'L'; }
    const std::filesystem::path& root() const noexcept override { return root_; }

private:
    std::string& events_;
    std::filesystem::path root_ = "/example/instance";
};

/// 组合测试绑定和密钥，供实例校验两者的一致性。
class ContentKeysFixture final : public ContentBindingReader, public ContentKeyStore {
    /// 持有测试所需的内容保护资源。
    struct Protection final : ContentProtection {
        ContentBinding value;
        std::string& events;
        Protection(ContentBinding b, std::string& log) : value(b), events(log) {}
        ~Protection() override { events += 'K'; }
        ContentBinding binding() const noexcept override { return value; }
    };

public:
    ContentBinding stored{}, actual{};
    std::string events;
    bool returnNull = false;
    ContentResult<ContentBinding> readBinding(const InstanceLease&) override { return stored; }
    ContentResult<std::unique_ptr<ContentProtection>> load(const ContentConfiguration&,
                                                           const std::vector<std::filesystem::path>&, std::optional<ContentBinding>) override {
        if (returnNull) return std::unique_ptr<ContentProtection>{};
        return std::make_unique<Protection>(actual, events);
    }
};
}  // namespace anof::test

namespace anof::test {
/// 模拟同一次 Append 的同步、确认和删除顺序。没有数据读写或完整恢复能力。
class AppendCleanupFixture final : public ContentAppendFile {
public:
    AppendCleanupFixture(UploadId upload, const ContentCheckpoint& before, ContentPatch candidate,
                         ContentObservation observation)
        : current(observation), upload_(upload), before_(before), candidate_(std::move(candidate)) {}
    ContentObservation current;
    bool failDirectorySync = false;
    unsigned reads = 0, unlinks = 0, directorySyncs = 0;

    ContentResult<ContentPatch> syncPatch(UploadGeneration generation) override {
        if (synced_ || !confirmContentPatch(before_, generation, candidate_)) return ContentError::Integrity;
        synced_.emplace(upload_, before_, candidate_, current);
        return candidate_;
    }

    /// 模拟确认提交后的尾槽清理，供测试检查调用时机。
    ContentStatus finishCommittedPatch(const CommittedContentPatch& receipt) override {
        if (!synced_) return ContentError::Integrity;
        auto slot = synced_->consume(receipt, current);
        if (auto* error = std::get_if<ContentError>(&slot)) return *error;
        if (std::get<TailSlot>(slot) == TailSlot::None) return std::monostate{};
        if (std::get<TailSlot>(slot) == TailSlot::A)
            current.slotA.reset();
        else
            current.slotB.reset();
        ++unlinks;
        ++directorySyncs;
        if (failDirectorySync) return ContentError::UnknownEffect;
        return std::monostate{};
    }
    ContentResult<ContentObservation> observe() override { return current; }
    ContentStatus read(UploadOffset, std::size_t, const VersionWindow&, TransferBlock&) override {
        ++reads;
        return ContentError::Integrity;
    }
    ContentStatus write(UploadOffset, const TransferBlock&) override { return ContentError::Integrity; }
    ContentStatus sealAndSync(const Sha256&) override { return ContentError::Integrity; }
    ContentStatus reconcileAndSync() override { return ContentError::Integrity; }

private:
    UploadId upload_;
    ContentCheckpoint before_;
    ContentPatch candidate_;
    std::optional<SyncedContentPatch> synced_;
};
}  // namespace anof::test
