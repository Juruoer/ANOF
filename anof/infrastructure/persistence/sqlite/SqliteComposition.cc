#include <anof/infrastructure/persistence/sqlite/SqliteBlobRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteStorageRepository.h>
#include <anof/infrastructure/persistence/sqlite/internal/ActivityRead.h>
#include <anof/infrastructure/persistence/sqlite/internal/ContentRows.h>

namespace anof::infrastructure::sqlite::detail {
namespace {
using namespace activity;
/// 以空间根标识排除根节点，回收树根没有父节点但仍计入成员。
template <class Consume>
void trees(SqliteConnection& db, StorageComposition& result, Consume consume) {
    auto rows = take(SqliteStatement::prepare(db, R"sql(
SELECT n.kind,n.trashed,b.size,n.id=s.root_node_id,
       (n.trashed=(n.trash_entry_id IS NOT NULL)) AND (n.kind=(n.blob_id IS NOT NULL)) AND
       ((n.trashed=0 AND ((n.id=s.root_node_id AND n.parent_id IS NULL AND n.kind=0)
         OR (n.id<>s.root_node_id AND p.kind=0 AND p.trashed=0 AND p.space_id=n.space_id)))
        OR (n.trashed=1 AND n.id<>s.root_node_id AND t.space_id=n.space_id AND
            ((n.id=t.root_node_id AND n.parent_id IS NULL AND t.kind=n.kind)
             OR (n.id<>t.root_node_id AND p.kind=0 AND p.trash_entry_id=n.trash_entry_id AND p.space_id=n.space_id))))
FROM nodes n LEFT JOIN spaces s ON s.id=n.space_id LEFT JOIN blobs b ON n.blob_id=b.id
LEFT JOIN nodes p ON p.id=n.parent_id LEFT JOIN trash_entries t ON t.id=n.trash_entry_id
)sql"));
    while (take(rows->step())) {
        ensure(take(readBoolean(*rows, 4)));
        if (take(readBoolean(*rows, 3))) continue;
        consume();
        auto& tree = take(readBoolean(*rows, 1)) ? result.trash : result.live;
        if (take(readBoolean(*rows, 0))) {
            tree.files = take(tree.files.add(1));
            tree.logicalBytes = take(tree.logicalBytes.add(take(rows->integer(2))));
        } else
            tree.directories = take(tree.directories.add(1));
    }
}
/// 按引用索引分组，同一对象只结算一次。丢失对象或引用正在删除的对象均中止。
template <class Consume>
void objects(SqliteConnection& db, StorageComposition& result, ContentFormat format, Consume consume) {
    auto rows = take(SqliteStatement::prepare(db, R"sql(
WITH refs AS (SELECT blob_id,count(*) n FROM nodes WHERE blob_id IS NOT NULL GROUP BY blob_id)
SELECT n,b.size,b.state,b.content_format,b.file_bytes,b.index_bytes,b.unreferenced_at,b.charged_bytes
FROM refs LEFT JOIN blobs b ON b.id=refs.blob_id
)sql"));
    NodeCount refs;
    auto& totals = result.content;
    while (take(rows->step())) {
        consume();
        auto n = take(rows->integer(0)), state = take(rows->integer(2));
        ensure(n > 0 && (state == 0 || state == 2) && take(rows->isNull(6)) && take(rows->integer(3)) == static_cast<int>(format));
        auto size = take(readQuantity<FileLength>(*rows, 1));
        auto charge = take(contentCharge(format, size));
        auto charged = take(rows->integer(7));
        ensure(take(rows->integer(4)) == charge.file.value() && take(rows->integer(5)) == charge.index.value() &&
               (state == 0 ? charged == charge.retained.value() : charged >= charge.retained.value()));
        refs = take(refs.add(n));
        totals.uniqueObjects = take(totals.uniqueObjects.add(1));
        if (n > 1) totals.sharedObjects = take(totals.sharedObjects.add(1));
        totals.uniqueBytes = take(totals.uniqueBytes.add(size.value()));
        totals.envelopeBytes = take(totals.envelopeBytes.add(charge.file.value() - size.value()));
        totals.indexBytes = take(totals.indexBytes.add(charge.index.value()));
    }
    ensure(refs == take(result.live.files.add(result.trash.files.value())));
}
/// 清理责任只参与物理预留核对，不再占用活动上传的进度计数。
template <class Consume>
void uploads(SqliteConnection& db, StorageComposition& result, ContentFormat format, Consume consume) {
    auto rows = take(SqliteStatement::prepare(db,
                                              "SELECT u.state,u.length,u.durable_offset,c.reserved,c.format,c.confirmed,c.length FROM uploads u LEFT JOIN contents c ON c.upload_id=u.id WHERE u.state<5 OR u.cleanup_pending=1"));
    ByteCount reserved;
    auto& totals = result.uploads;
    while (take(rows->step())) {
        auto state = take(rows->integer(0));
        auto length = take(readQuantity<FileLength>(*rows, 1));
        auto offset = take(rows->integer(2));
        auto charge = take(contentCharge(format, length));
        ensure(state >= 0 && state <= 8 && offset >= 0 && offset <= length.value() && take(rows->integer(3)) == charge.reservation.value() &&
               take(rows->integer(4)) == static_cast<int>(format) && take(rows->integer(5)) == offset && take(rows->integer(6)) == length.value());
        reserved = take(reserved.add(charge.reservation.value()));
        if (state >= 5) continue;
        consume();
        totals.active = take(totals.active.add(1));
        totals.confirmed = take(totals.confirmed.add(offset));
        totals.unwritten = take(totals.unwritten.add(length.value() - offset));
    }
    ensure(reserved == result.ledger.reserved);
}
}  // namespace
Result<StorageComposition> storageComposition(SqliteTransactionContext& ctx, UtcTime at, QueryBudget budget) {
    if (!validActivityTime(at)) return ErrorCode::InvalidArgument;
    return activity::bounded<StorageComposition>(ctx, budget, [&](auto consume) {
        StorageComposition result{};
        result.sampledAt = at;
        auto& db = ctx.connection();
        auto format = take(ContentRows(ctx).contentBinding()).format;
        result.ledger = take(SqliteStorageRepository(ctx).get());
        trees(db, result, consume);
        objects(db, result, format, consume);
        uploads(db, result, format, consume);
        // 先逐项防溢出，再复用 GC 汇总，避免 SQLite 的 SUM 溢出被归为内部故障。
        ByteCount retained;
        auto charges = take(SqliteStatement::prepare(db, "SELECT charged_bytes FROM blobs UNION ALL SELECT charged_bytes FROM quarantine_entries"));
        while (take(charges->step())) retained = take(retained.add(take(charges->integer(0))));
        ensure(retained == result.ledger.retained);
        result.gc = take(SqliteBlobRepository(ctx).gcStatistics());
        ensure(bool(result.savings()));
        return result;
    });
}
}  // namespace anof::infrastructure::sqlite::detail
