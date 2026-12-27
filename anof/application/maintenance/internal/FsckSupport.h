// 汇集检查和修复内部共用的证据转换、失败传递与复核工具。

#pragma once
#include <anof/application/maintenance/Fsck.h>

#include <type_traits>
namespace anof::maintenance {
/// 生成尚未产生副作用的失败记录，已执行的动作需要另行标注结果。
inline MaintenanceFailure failure(const MaintenanceContext& c, MaintenanceError e, MaintenanceStage stage = MaintenanceStage::Inspect) {
    return { e, stage, c.operationId, MaintenanceOutcome::NotStarted, MaintenanceReportStatus::Incomplete, {}, {} };
}

/// 解包维护结果，失败时抛出原维护错误交给外层统一处理。
template <class T>
T take(MaintenanceResult<T> r) {
    if (!r) throw r.error();
    return std::move(r).value();
}

/// 解包维护结果，失败时抛出原维护错误交给外层统一处理。
inline void take(MaintenanceResult<void> r) {
    if (!r) throw r.error();
}

/// 将内部计算失败转换为当前操作的维护异常。
template <class T>
T checked(const MaintenanceContext& c, Result<T> r) {
    if (!r) throw failure(c, MaintenanceError::InternalError);
    return std::move(r).value();
}

/// 检查当前阶段是否仍允许继续，失败时中断执行。
inline void check(const MaintenanceContext& c, MaintenanceStage stage = MaintenanceStage::Inspect) { take(validateMaintenanceCall(c, c.operationId, stage)); }

/// 核对恢复依赖的事实是否仍与之前观察到的一致。
inline bool same(const FileEvidence& a, const FileEvidence& b) {
    return a.device == b.device && a.inode == b.inode && a.size == b.size && a.mtimeNs == b.mtimeNs &&
           a.ctimeNs == b.ctimeNs;
}

/// 核对恢复依赖的事实是否仍与之前观察到的一致。
inline bool same(const MaintenanceFingerprint& a, const MaintenanceFingerprint& b) { return a.metadata == b.metadata && a.inventory == b.inventory; }

/// 构造紧邻目标之前的续读位置，使排他分页能从目标本身开始。
template <class Id>
std::optional<Id> before(Id id) {
    auto s = id.toString();
    for (auto i = s.size(); i--;) {
        if (s[i] == '-') continue;
        if (s[i] == '0') {
            s[i] = 'f';
            continue;
        }
        s[i] = s[i] == 'a' ? '9' : static_cast<char>(s[i] - 1);
        break;
    }
    auto value = Id::parse(s);
    return value ? std::optional<Id>{ value.value() } : std::nullopt;
}
template <class T>
bool less(const T& a, const T& b) { return a < b; }
template <class Tag, std::int64_t Min, std::int64_t Max>
bool less(Quantity<Tag, Min, Max> a, Quantity<Tag, Min, Max> b) { return a.value() < b.value(); }

/// 逐页检查推进方向和单页大小，发现重复游标时中止，避免无界循环。
template <class Id, class Fetch, class Visit>
void pages(const MaintenanceContext& c, Fetch fetch, Visit visit) {
    std::optional<Id> cursor;
    std::size_t count = 0;
    do {
        check(c);
        auto page = take(fetch(cursor));
        if (page.items.size() > 200 || (page.next && cursor && !less(*cursor, *page.next))) throw failure(c, MaintenanceError::CheckIncomplete);
        for (const auto& row : page.items) {
            if constexpr (!std::is_same_v<Id, UploadId>) {
                if (++count > 100000) throw failure(c, MaintenanceError::CheckIncomplete);
            }
            visit(row);
        }
        cursor = page.next;
    } while (cursor);
}
}  // namespace anof::maintenance
namespace anof::maintenance {
/// 计算继续执行所需的现场指纹，供重入时核对计划。
MaintenanceFingerprint continuation(const MaintenanceContext&, MetadataInspectionReader&, MaintenanceFileStore&,
                                    const InstanceLease&, MaintenanceDigest&, const MaintenancePlan&, const Sha256& configuration);
}  // namespace anof::maintenance
