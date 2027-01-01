// 核对同一快照的存储组成，区分逻辑引用、对象开销与在途上传。
#pragma once
#include <anof/core/Clock.h>
#include <anof/domain/drive/NodeAccounting.h>
#include <anof/domain/transfer/Storage.h>

#include <initializer_list>

namespace anof {
/// 按树成员计数，空间根不计入目录数。
struct TreeUsage {
    NodeCount files, directories;
    ByteCount logicalBytes;
};
/// 仅汇总仍有文件引用的对象，同一对象在正常树和回收树之间只计一次。
struct ReferencedContent {
    NodeCount uniqueObjects, sharedObjects;
    ByteCount uniqueBytes, envelopeBytes, indexBytes;
};
/// 活动上传的逻辑进度，终态清理中的物理预留仅出现在总账中。
struct UploadProgressTotals {
    NodeCount active;
    ByteCount confirmed, unwritten;
};
/// 由引用与对象差值推导，不能用于核销物理空间。
struct ReferenceSavings {
    NodeCount extraReferences;
    ByteCount savedBytes;
};
/// 管理员按需获取的完整快照。GC 各项已经包含在 retained 内。
struct StorageComposition {
    UtcTime sampledAt;
    TreeUsage live, trash;
    ReferencedContent content;
    UploadProgressTotals uploads;
    StorageSnapshot ledger;
    GcStatistics gc;

    /// 拒绝聚合溢出或自相矛盾的计量，不能通过无符号回绕制造节省量。
    Result<ReferenceSavings> savings() const {
        const auto files = live.files.add(trash.files.value());
        const auto directories = live.directories.add(trash.directories.value());
        if (!files || !directories) return ErrorCode::IntegrityError;
        const auto nodes = files.value().add(directories.value().value());
        if (!nodes || nodes.value().value() > kInstanceNodeLimit) return ErrorCode::IntegrityError;
        const auto bytes = live.logicalBytes.add(trash.logicalBytes.value());
        const auto objects = content.uniqueObjects.value(), shared = content.sharedObjects.value();
        if (!bytes || !validateStorageStatistics(gc, ledger.retained) || !ledger.retained.add(ledger.reserved.value()) ||
            (!live.files.value() && live.logicalBytes.value()) || (!trash.files.value() && trash.logicalBytes.value()) ||
            objects > files.value().value() || shared > objects || content.uniqueBytes.value() > bytes.value().value()) return ErrorCode::IntegrityError;
        const auto extra = files.value().value() - objects;
        const auto saved = bytes.value().value() - content.uniqueBytes.value();
        if ((!objects && files.value().value()) || shared > extra || (!shared && (extra || saved)) ||
            (!objects && (content.envelopeBytes.value() || content.indexBytes.value()))) return ErrorCode::IntegrityError;
        auto cost = content.uniqueBytes;
        // 不可用对象仍可能有引用，其费用不能在这里再加一次。
        for (auto part : { content.envelopeBytes, content.indexBytes, gc.pendingBytes, gc.quarantinedBytes }) {
            auto sum = cost.add(part.value());
            if (!sum) return ErrorCode::IntegrityError;
            cost = sum.value();
        }
        const auto length = uploads.confirmed.add(uploads.unwritten.value());
        if (cost.value() > ledger.retained.value() || !length || length.value().value() > ledger.reserved.value() ||
            (!uploads.active.value() && length.value().value())) return ErrorCode::IntegrityError;
        return ReferenceSavings{ NodeCount::from(extra).value(), ByteCount::from(saved).value() };
    }
};
}  // namespace anof
