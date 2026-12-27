// 在离线维护中核对内容证据、复制对象并检查备份索引与清单是否相符。

#pragma once
#include <anof/application/ports/ContentStore.h>
#include <anof/application/ports/MaintenanceFileStore.h>

namespace anof {
/// 将对象的原文描述与实际备份文件的摘要分开保存。
struct BackupContent {
    Blob blob;
    BackupFileDigest stored;
};

/// 按 BlobId 递增顺序追加，遇到错误即放弃本轮校验。只有读完整个索引并与清单核对后才能接受。
class ContentIndexValidator {
public:
    explicit ContentIndexValidator(ContentBinding binding) : binding_(binding) {}

    /// 按对象标识顺序加入一项内容索引，分别累计原文和存储用量。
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

    /// 遍历结束后与清单核对累计结果。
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

/// 检查和复制备份中的内容对象，维护原文描述与物理文件之间的索引。
/// 由持有内容密钥的维护适配器实现。索引随规范化数据库一起保留，不从密文重新生成。
class ContentMaintenance {
public:
    virtual ~ContentMaintenance() = default;

    /// 按内容检查点核实磁盘文件，返回观察到的主文件与尾槽事实。
    virtual MaintenanceResult<ContentObservation> inspectContent(
        const MaintenanceContext&, const InstanceLease&, const TransferFileKey&,
        const ContentCheckpoint&, InspectionMode) = 0;

    /// 复制内容并返回实际存储文件的校验信息。
    virtual MaintenanceResult<BackupContent> copyContent(
        const MaintenanceContext&, const InstanceLease&, const MaintenanceDestination&,
        const Blob&, const ContentCheckpoint&, const FileEvidence&) = 0;

    /// 将当前对象的内容信息追加到备份索引。
    virtual MaintenanceResult<void> appendContentIndex(
        const MaintenanceContext&, const MaintenanceDestination&, const std::vector<BackupContent>&) = 0;

    /// 按对象标识续读内容索引，供恢复时逐页校验。
    virtual MaintenanceResult<Page<BackupContent, BlobId>> contentPage(
        const MaintenanceContext&, MaintenanceBackupSource&, PageSize, std::optional<BlobId>) = 0;
};
}  // namespace anof
