#pragma once
#include <anof/application/ports/ContentStore.h>
#include <anof/application/ports/MaintenanceFileStore.h>

namespace anof {
struct BackupContent {
    Blob blob;
    BackupFileDigest stored;
};
class ContentIndexValidator {
public:
    explicit ContentIndexValidator(ContentBinding binding) : binding_(binding) {}
    Result<void> append(const BackupContent& entry) {
        const auto& b = entry.blob;
        auto charge = contentCharge(b.format, b.size);
        if (!binding_.valid() || b.format != binding_.format || !b.contentId || !charge ||
            charge.value().file != entry.stored.size || (b.format == ContentFormat::Plain && b.sha256 != entry.stored.sha256))
            return ErrorCode::IntegrityError;
        auto files = files_.add(entry.stored.size.value());
        auto versions = versions_.add(charge.value().index.value());
        if (!files || !versions || !logical_.append(b)) return ErrorCode::IntegrityError;
        files_ = files.value();
        versions_ = versions.value();
        return {};
    }
    Result<void> finish(const BackupManifest& manifest) const {
        if (!validateContentManifest(manifest) || !(binding_ == manifest.content) ||
            files_ != manifest.physicalBytes || versions_ != manifest.versionBytes) return ErrorCode::IntegrityError;
        return logical_.finish(manifest.objects);
    }

private:
    ContentBinding binding_;
    BackupIndexValidator logical_;
    ByteCount files_, versions_;
};

// 由持有内容密钥的维护适配器实现。索引随规范化数据库一起保留，不从密文重新生成。
class ContentMaintenance {
public:
    virtual ~ContentMaintenance() = default;
    virtual MaintenanceResult<ContentObservation> inspectContent(
        const MaintenanceContext&, const InstanceLease&, const TransferFileKey&,
        const ContentCheckpoint&, InspectionMode) = 0;
    virtual MaintenanceResult<BackupContent> copyContent(
        const MaintenanceContext&, const InstanceLease&, const MaintenanceDestination&,
        const Blob&, const ContentCheckpoint&, const FileEvidence&) = 0;
    virtual MaintenanceResult<void> appendContentIndex(
        const MaintenanceContext&, const MaintenanceDestination&, const std::vector<BackupContent>&) = 0;
    virtual MaintenanceResult<Page<BackupContent, BlobId>> contentPage(
        const MaintenanceContext&, MaintenanceBackupSource&, PageSize, std::optional<BlobId>) = 0;
};
}  // namespace anof
