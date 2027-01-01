#include <anof/infrastructure/persistence/sqlite/SqliteBrowseSchema.h>
#include <anof/infrastructure/persistence/sqlite/SqliteFunctions.h>
#include <anof/infrastructure/persistence/sqlite/SqliteSchema.h>
#include <anof/infrastructure/persistence/sqlite/SqliteStatement.h>
#include <fcntl.h>
#include <sqlite3.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <memory>
#include <string>

#include "SqliteSchemaSql.h"

namespace anof::infrastructure::sqlite {
static_assert(kSqliteSchemaVersion == 15 && kContentInstanceFormat == kSqliteSchemaVersion, "Update current.sql with the instance format");
namespace {
/// 保护结构检查和建库中途返回的路径，活动事务由析构清理。
class RollbackGuard {
public:
    explicit RollbackGuard(SqliteConnection& connection) : connection_(connection) {}
    ~RollbackGuard() { (void)connection_.rollback(); }

private:
    SqliteConnection& connection_;
};
/// 读取单个整数结果，拒绝缺行或列类型异常。
Result<std::int64_t> scalar(SqliteConnection& connection, std::string_view sql) {
    auto statement = SqliteStatement::prepare(connection, sql);
    if (!statement) return statement.error();
    auto row = statement.value()->step();
    if (!row) return row.error();
    if (!row.value()) return ErrorCode::IntegrityError;
    return statement.value()->integer(0);
}

/// 用内存参考库逐项核对持久对象定义，不运行待检库中的脚本。
Result<void> verifyDefinition(SqliteConnection& connection) {
    // 参考库只执行编译进程序的 DDL，绝不执行数据库记录的 definition。
    sqlite3* raw = nullptr;
    const int code = sqlite3_open_v2(":memory:", &raw, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX, nullptr);
    std::unique_ptr<sqlite3, decltype(&sqlite3_close_v2)> reference(raw, sqlite3_close_v2);
    if (code != SQLITE_OK) return sqliteError(code, SqliteOperation::Open);
    auto functions = registerSqliteFunctions(raw);
    if (!functions) return functions.error();
    int result = sqlite3_exec(raw, kSchemaSql, nullptr, nullptr, nullptr);
    if (result != SQLITE_OK) return sqliteError(result, SqliteOperation::Step);
    sqlite3_stmt* query = nullptr;
    result = sqlite3_prepare_v2(
        raw, "SELECT type,name,tbl_name,sql FROM sqlite_schema WHERE name NOT GLOB 'sqlite_*' ORDER BY name", -1, &query,
        nullptr);
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> expected(query, sqlite3_finalize);
    if (result != SQLITE_OK) return sqliteError(result, SqliteOperation::Prepare);
    std::int64_t count = 0;
    while ((result = sqlite3_step(query)) == SQLITE_ROW) {
        auto match = SqliteStatement::prepare(connection,
                                              "SELECT count(*) FROM sqlite_schema WHERE type=?1 AND name=?2 AND tbl_name=?3 AND sql=?4");
        if (!match) return match.error();
        for (int column = 0; column != 4; ++column) {
            const auto* text = sqlite3_column_text(query, column);
            if (!text) return ErrorCode::InternalError;
            auto bound = match.value()->bindText(
                column + 1, std::string_view(reinterpret_cast<const char*>(text),
                                             static_cast<std::size_t>(sqlite3_column_bytes(query, column))));
            if (!bound) return bound.error();
        }
        auto row = match.value()->step();
        if (!row) return row.error();
        if (!row.value()) return ErrorCode::IntegrityError;
        auto matches = match.value()->integer(0);
        if (!matches || matches.value() != 1) return ErrorCode::IntegrityError;
        ++count;
    }
    if (result != SQLITE_DONE) return sqliteError(result, SqliteOperation::Step);
    auto actual = scalar(connection, "SELECT count(*) FROM sqlite_schema WHERE name NOT GLOB 'sqlite_*'");
    if (!actual) return actual.error();
    if (actual.value() != count) return ErrorCode::IntegrityError;
    return {};
}

/// 在同一视图检查版本、结构、外键和数据库完整性。
Result<void> verifyInside(SqliteConnection& connection) {
    auto marker = scalar(connection, "PRAGMA user_version");
    if (!marker) return marker.error();
    if (marker.value() != kSqliteSchemaVersion) return ErrorCode::IntegrityError;
    auto exists = scalar(connection, "SELECT count(*) FROM sqlite_schema WHERE type='table' AND name='schema_info'");
    if (!exists) return exists.error();
    if (exists.value() != 1) return ErrorCode::IntegrityError;
    auto definition = verifyDefinition(connection);
    if (!definition) return definition.error();
    auto record = SqliteStatement::prepare(connection, "SELECT version, definition=?1 FROM schema_info WHERE singleton=1");
    if (!record) return record.error();
    auto bound = record.value()->bindText(1, kSchemaSql);
    if (!bound) return bound.error();
    auto row = record.value()->step();
    if (!row) return row.error();
    if (!row.value()) return ErrorCode::IntegrityError;
    auto version = record.value()->integer(0);
    auto matches = record.value()->integer(1);
    if (!version || !matches || version.value() != kSqliteSchemaVersion || matches.value() != 1) return ErrorCode::IntegrityError;
    // 审计清理可能已经移除最大号。允许高水位领先存活行，但不能回退或出现重复记录。
    for (std::string name : { "identity_audit_events", "deletion_audit_events", "transfer_policy_audit_events",
                              "transfer_audit_events", "user_limit_audit_events", "maintenance_audit_events" }) {
        auto valid = scalar(connection,
                            "SELECT count(*)<=1 AND coalesce(min(typeof(seq)='integer' AND seq>=0),1) "
                            "AND coalesce(max(seq),0)>=(SELECT coalesce(max(sequence),0) FROM " +
                                name +
                                ") FROM sqlite_sequence WHERE name='" + name + "'");
        if (!valid || !valid.value()) return ErrorCode::IntegrityError;
    }
    auto policyOwners = scalar(connection,
                               "SELECT NOT EXISTS(SELECT 1 FROM transfer_policy p JOIN users u ON p.user_id=u.id WHERE u.lifecycle<>0) "
                               "AND NOT EXISTS(SELECT 1 FROM transfer_policy_audit_events e JOIN users u ON e.actor_id=u.id WHERE u.role<>1)");
    if (!policyOwners) return policyOwners.error();
    if (policyOwners.value() != 1) return ErrorCode::IntegrityError;
    // 完整核验只在建库、重开和离线检查执行。普通提交由唯一键、触发器和延迟外键保护。
    {
        // 完整核验按活动分享沿父链检查，不要求已失效的节点仍然存在。
        auto broken = scalar(connection, R"sql(
SELECT EXISTS(SELECT 1 FROM shares s LEFT JOIN share_credentials c ON c.id=s.id
 WHERE (s.origin=0)<>(c.id IS NOT NULL) OR (s.origin=0 AND s.protected<>(c.password_hash IS NOT NULL))
 OR (s.reason IS NULL AND NOT EXISTS(
 WITH RECURSIVE chain(id,parent,space,depth) AS (
 SELECT id,parent_id,space_id,0 FROM nodes WHERE id=s.node_id AND kind=s.kind AND trashed=0
 UNION ALL SELECT n.id,n.parent_id,n.space_id,p.depth+1 FROM chain p JOIN nodes n ON n.id=p.parent
 WHERE n.space_id=p.space AND n.kind=0 AND n.trashed=0 AND p.depth<128)
 SELECT 1 FROM chain p JOIN spaces sp ON sp.id=p.space JOIN users u ON u.id=sp.owner_id
 WHERE sp.kind=0 AND u.id=s.owner AND u.lifecycle=0 AND sp.root_node_id=p.id AND p.parent IS NULL AND p.depth>0)))
)sql");
        if (!broken) return broken.error();
        if (broken.value()) return ErrorCode::IntegrityError;
        auto invalid = scalar(connection, R"sql(
            SELECT EXISTS(SELECT 1 FROM upload_deletions d
                LEFT JOIN users a ON a.id=d.user_id
                LEFT JOIN account_deletions task ON task.user_id=d.user_id
                LEFT JOIN uploads u ON u.id=d.upload_id
                LEFT JOIN uploads k ON k.user_id=d.user_id AND k.client_upload_id=d.client_upload_id
                WHERE a.id IS NULL OR a.lifecycle=2 OR task.phase>0 OR (k.id IS NOT NULL AND k.id<>d.upload_id)
                   OR (u.id IS NOT NULL AND (u.user_id<>d.user_id OR u.client_upload_id<>d.client_upload_id
                       OR u.state<6 OR u.cleanup_pending<>1 OR u.terminal_at IS NULL
                       OR u.terminal_at>d.deleted_at OR u.forget_after IS NOT d.forget_after)))
        )sql");
        if (!invalid) return invalid.error();
        if (invalid.value()) return ErrorCode::IntegrityError;
    }
    auto foreignKeys = SqliteStatement::prepare(connection, "PRAGMA foreign_key_check");
    if (!foreignKeys) return foreignKeys.error();
    row = foreignKeys.value()->step();
    if (!row) return row.error();
    if (row.value()) return ErrorCode::IntegrityError;
    // 直接 PRAGMA 保留一条诊断上限；只接受唯一的 ok，不回显损坏内容。
    auto integrity = SqliteStatement::prepare(connection, "PRAGMA integrity_check(1)");
    if (!integrity) return integrity.error();
    row = integrity.value()->step();
    if (!row) return row.error();
    if (!row.value()) return ErrorCode::IntegrityError;
    auto ok = integrity.value()->boundedTextView(0, 2);
    if (!ok || ok.value() != "ok") return ErrorCode::IntegrityError;
    row = integrity.value()->step();
    if (!row) return row.error();
    return row.value() ? Result<void>(ErrorCode::IntegrityError) : Result<void>();
}
}  // namespace

/// 只有重开明确因完整性受阻的任务时允许保留待修正的用量差异。
static Result<void> checkDeletionEvidence(SqliteConnection&, bool allowBlockedQuota);

Result<void> verifySqliteSchema(SqliteConnection& connection, DeletionInspection inspection) {
    if (connection.inTransaction()) return ErrorCode::InvalidArgument;
    auto settings = connection.verifySettings();
    if (!settings) return settings.error();
    auto begun = connection.execute("BEGIN");
    if (!begun) return begun.error();
    RollbackGuard guard(connection);
    auto verified = verifyInside(connection);
    if (!verified) return verified.error();
    auto evidence = verifySqliteBrowseEvidence(connection);
    if (!evidence) return evidence.error();
    auto deletion = checkDeletionEvidence(connection, inspection == DeletionInspection::ReopenTask);
    if (!deletion) return deletion.error();
    return connection.rollback();
}

Result<std::unique_ptr<SqliteConnection>> openSqliteDatabase(const std::filesystem::path& path, SqliteOptions options) {
    auto connection = SqliteConnection::open(path, options, SqliteOpenMode::Inspect);
    if (!connection) return connection.error();
    auto verified = verifySqliteSchema(*connection.value());
    if (!verified) return verified.error();
    return std::move(connection).value();
}

Result<void> createSqliteSchema(SqliteConnection& connection) {
    auto begun = connection.beginWrite();
    if (!begun) return begun.error();
    RollbackGuard guard(connection);
    auto objects = scalar(connection, "SELECT count(*) FROM sqlite_schema WHERE name NOT GLOB 'sqlite_*'");
    if (!objects) return objects.error();
    if (objects.value() != 0) {
        auto verified = verifyInside(connection);
        if (!verified) return verified.error();
        auto evidence = verifySqliteBrowseEvidence(connection);
        if (!evidence) return evidence.error();
        auto deletion = verifySqliteDeletionEvidence(connection);
        if (!deletion) return deletion.error();
        return connection.rollback();
    }
    auto marker = scalar(connection, "PRAGMA user_version");
    if (!marker) return marker.error();
    if (marker.value() != 0) return ErrorCode::IntegrityError;
    auto created = connection.execute(kSchemaSql);
    if (!created) return created.error();
    {
        auto record = SqliteStatement::prepare(connection, "INSERT INTO schema_info VALUES(1,?1,?2,?3)");
        if (!record) return record.error();
        auto bound = record.value()->bindInt64(1, kSqliteSchemaVersion);
        if (!bound) return bound.error();
        bound = record.value()->bindText(2, kSchemaSql);
        if (!bound) return bound.error();
        const auto now = std::chrono::floor<std::chrono::microseconds>(std::chrono::system_clock::now());
        bound = record.value()->bindInt64(3, now.time_since_epoch().count());
        if (!bound) return bound.error();
        auto row = record.value()->step();
        if (!row) return row.error();
        if (row.value()) return ErrorCode::IntegrityError;
    }
    auto verified = verifyInside(connection);
    if (!verified) return verified.error();
    return connection.commit();
}

Result<void> verifySqliteBrowseEvidence(SqliteConnection& c) {
    auto invalid = scalar(c, std::string("SELECT ") +
                                 "EXISTS(SELECT 1 FROM trash_entries t LEFT JOIN trash_paths p ON p.trash_id=t.id WHERE p.trash_id IS NULL) "
                                 "OR EXISTS(SELECT 1 FROM trash_paths p LEFT JOIN trash_entries t ON t.id=p.trash_id WHERE t.id IS NULL "
                                 "OR CASE WHEN NOT json_valid(p.segments) THEN 1 ELSE json_type(p.segments)<>'array' OR json_array_length(p.segments) NOT BETWEEN 1 AND 128 "
                                 "OR json_extract(p.segments,'$[#-1]') IS NOT t.original_name "
                                 "OR EXISTS(SELECT 1 FROM json_each(p.segments) WHERE type<>'text' OR NOT anof_node_name(value)) END)");
    if (!invalid) return invalid.error();
    if (invalid.value()) return ErrorCode::IntegrityError;
    return {};
}

static Result<void> checkDeletionEvidence(SqliteConnection& c, bool allowBlockedQuota) {
    auto invalid = scalar(c,
                          "SELECT EXISTS(SELECT 1 FROM users u LEFT JOIN account_deletions d ON d.user_id=u.id WHERE "
                          "(u.lifecycle=0 AND d.user_id IS NOT NULL) OR (u.lifecycle<>0 AND (d.user_id IS NULL OR u.enabled<>0 OR u.role<>0)) "
                          "OR (u.lifecycle=1 AND (d.state=2 OR NOT EXISTS(SELECT 1 FROM spaces s WHERE s.owner_id=u.id AND s.kind=0))) "
                          "OR (u.lifecycle=2 AND (d.state<>2 OR u.login IS NOT NULL OR u.display_name IS NOT NULL OR u.password_hash IS NOT NULL OR EXISTS(SELECT 1 FROM spaces s WHERE s.owner_id=u.id))) "
                          "OR (u.lifecycle<>0 AND EXISTS(SELECT 1 FROM sessions s WHERE s.user_id=u.id AND s.revoked=0))) "
                          "OR EXISTS(SELECT 1 FROM account_deletions d LEFT JOIN users u ON u.id=d.user_id WHERE u.id IS NULL) "
                          "OR EXISTS(SELECT 1 FROM account_deletions d JOIN spaces s ON s.owner_id=d.user_id LEFT JOIN nodes n ON n.id=s.root_node_id WHERE d.phase=2 AND (n.id IS NULL OR n.parent_id IS NOT NULL OR n.trashed<>0 OR n.kind<>0 OR (SELECT count(*) FROM nodes WHERE space_id=s.id)<>1)) "
                          "OR EXISTS(SELECT 1 FROM uploads u WHERE u.state<5 AND NOT EXISTS(SELECT 1 FROM spaces s WHERE s.id=u.space_id)) "
                          "OR EXISTS(SELECT 1 FROM spaces s WHERE NOT EXISTS(SELECT 1 FROM space_identities h WHERE h.id=s.id)) "
                          "OR EXISTS(SELECT 1 FROM account_deletions d WHERE d.phase>0 AND (EXISTS(SELECT 1 FROM uploads u WHERE u.user_id=d.user_id AND (u.state<5 OR u.cleanup_pending=1)) "
                          "OR EXISTS(SELECT 1 FROM public_contribution_quotas q WHERE q.user_id=d.user_id AND (q.reserved_bytes<>0 OR q.reserved_nodes<>0)))) "
                          "OR EXISTS(SELECT 1 FROM users u JOIN spaces s ON s.owner_id=u.id LEFT JOIN space_quotas q ON q.space_id=s.id WHERE u.lifecycle=1 AND (q.space_id IS NULL "
                          "OR ((NOT " +
                              std::to_string(allowBlockedQuota) +
                              " OR NOT EXISTS(SELECT 1 FROM account_deletions d WHERE d.user_id=u.id AND d.state=1 AND d.reason=1)) AND (q.used_nodes<>(SELECT count(*) FROM nodes n WHERE n.space_id=s.id) "
                              "OR q.used_bytes<>(SELECT coalesce(sum(b.size),0) FROM nodes n JOIN blobs b ON b.id=n.blob_id WHERE n.space_id=s.id)))))");
    if (!invalid) return invalid.error();
    if (invalid.value()) return ErrorCode::IntegrityError;
    auto unreachable = scalar(c,
                              "WITH RECURSIVE active(space,id,depth) AS (SELECT s.id,s.root_node_id,0 FROM spaces s JOIN users u ON u.id=s.owner_id WHERE u.lifecycle=1 "
                              "UNION ALL SELECT a.space,n.id,a.depth+1 FROM active a JOIN nodes n ON n.parent_id=a.id AND n.space_id=a.space WHERE n.trashed=0 AND a.depth<128) "
                              "SELECT EXISTS(SELECT 1 FROM spaces s JOIN users u ON u.id=s.owner_id WHERE u.lifecycle=1 AND "
                              "(SELECT count(*) FROM active a WHERE a.space=s.id)<>(SELECT count(*) FROM nodes n WHERE n.space_id=s.id AND n.trashed=0))");
    if (!unreachable) return unreachable.error();
    return unreachable.value() ? Result<void>(ErrorCode::IntegrityError) : Result<void>{};
}

Result<void> verifySqliteDeletionEvidence(SqliteConnection& c) { return checkDeletionEvidence(c, false); }

Result<void> createSqliteDatabase(const std::filesystem::path& path, SqliteOptions options) {
    const auto name = path.string();
    if (name.empty() || name == ":memory:" || name.find('\0') != name.npos || options.busyTimeoutMs < 0 ||
        options.busyTimeoutMs > 5000)
        return ErrorCode::InvalidArgument;
    // 缺失主库不代表伴随文件可以被重用；保留孤立 WAL/journal 等现场。
    for (const char* suffix : { "-wal", "-shm", "-journal" }) {
        struct stat companion {};
        if (::lstat((name + suffix).c_str(), &companion) == 0) return ErrorCode::Conflict;
        if (errno != ENOENT) return ErrorCode::InternalError;
    }
    const int fd = ::open(path.c_str(), O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) {
        if (errno == EEXIST) return ErrorCode::Conflict;
        if (errno == ENOENT) return ErrorCode::NotFound;
        if (errno == ENOSPC || errno == EDQUOT) return ErrorCode::StorageFull;
        return ErrorCode::InternalError;
    }
    // 保留 fd 到 SQLite 连接关闭后，失败保留文件，避免回滚现场被隐式删除。
    struct CloseFd {
        int fd;
        ~CloseFd() { ::close(fd); }
    } held{ fd };
    struct stat status {};
    if (::fstat(fd, &status) != 0) return ErrorCode::InternalError;
    if (!S_ISREG(status.st_mode) || status.st_uid != ::geteuid() || status.st_nlink != 1 ||
        (status.st_mode & 07777) != 0600)
        return ErrorCode::IntegrityError;
    auto connection = SqliteConnection::open(path, options);
    if (!connection) return connection.error();
    return createSqliteSchema(*connection.value());
}
}  // namespace anof::infrastructure::sqlite
