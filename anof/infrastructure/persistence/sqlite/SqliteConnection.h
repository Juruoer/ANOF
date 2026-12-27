// 封装单线程数据库连接及其可复用状态。

#pragma once

#include <anof/core/Result.h>
#include <anof/infrastructure/persistence/sqlite/SqliteError.h>
#include <anof/infrastructure/persistence/sqlite/SqliteOptions.h>

#include <filesystem>
#include <memory>
#include <string_view>

struct sqlite3;

namespace anof::infrastructure::sqlite {

/// 指定连接的打开方式和日志策略。Create 允许建库，Inspect 不切换日志模式。
/// 在线只读连接跟随 WAL，备份读取与维护副本另行配置。
enum class SqliteOpenMode { Existing,
                            Create,
                            Inspect,
                            MaintenanceCopy,
                            OnlineRead,
                            BackupRead };

/// 管理一条 SQLite 连接的配置、读写事务和失败后的可用状态。
/// 使用方在同一线程上选择读快照或写事务，结束当前操作后才能复用连接。
/// 连接须比借用它的语句活得久，不能确认事务已结束时应丢弃连接。
/// 打开连接只配置运行参数，建表和结构核验由上层入口负责。
class SqliteConnection {
public:
    /// 按模式打开并配置一条独占连接，结构校验由上层入口完成。
    static Result<std::unique_ptr<SqliteConnection>> open(
        const std::filesystem::path& path, SqliteOptions options = {}, SqliteOpenMode mode = SqliteOpenMode::Existing);
    ~SqliteConnection();
    SqliteConnection(const SqliteConnection&) = delete;
    SqliteConnection& operator=(const SqliteConnection&) = delete;

    /// 执行内部固定语句，业务值应通过预编译语句绑定。
    Result<void> execute(std::string_view sql);
    /// 回读连接设置，避免在错误的持久化或约束模式下工作。
    Result<void> verifySettings();
    /// 先验证连接设置，再立即取得写事务。
    Result<void> beginWrite();
    /// 限制连接只读并开始事务，首次实际查询确定读取视图。
    Result<void> beginRead();
    /// 结束快照并恢复查询模式，恢复失败后连接不可复用。
    Result<void> endRead();
    /// 提交当前写事务。提交出错时只有能证明已回滚才允许按未提交处理。
    Result<void> commit();
    /// 结束仍活动的事务，不能确认结束时停用连接。
    Result<void> rollback();
    /// 检查底层连接是否仍处于事务中，提交出错后用于判断能否尝试回滚。
    bool inTransaction() const noexcept;
    /// 判断连接是否仍允许复用。事务或只读模式清理失败后须丢弃连接。
    bool usable() const noexcept { return usable_; }
    /// 借用最近一次诊断，后续数据库操作可能覆盖它。
    const SqliteDiagnostic& diagnostic() const noexcept { return diagnostic_; }

    /// 取得底层 SQLite 句柄供内部语句和故障测试借用，连接销毁后失效。
    sqlite3* handle() const noexcept { return handle_; }
    /// 保留操作阶段和错误号，不向调用者泄露语句或绑定值。
    Error recordError(int code, SqliteOperation operation);

private:
    explicit SqliteConnection(sqlite3* handle) : handle_(handle) {}
    /// 按打开模式设置锁等待、扩展函数和连接选项。
    Result<void> configure(SqliteOptions options, SqliteOpenMode mode);
    sqlite3* handle_;
    bool usable_ = true;
    bool maintenanceCopy_ = false;
    SqliteDiagnostic diagnostic_;
};

}  // namespace anof::infrastructure::sqlite
