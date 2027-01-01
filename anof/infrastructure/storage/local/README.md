# 本地内容与维护文件

本目录负责实例中的上传临时文件、不可变内容对象，以及离线维护制品。应用使用类型化 ID 指定文件，适配器负责安全打开、分块 I/O、哈希、同步和不覆盖发布；数据库状态及恢复决策由应用与 SQLite 仓储管理。

一次 PATCH 先按数据库确认点打开上传，在磁盘上写入并同步候选数据。元数据线程提交偏移和版本后，磁盘线程才能清理旧尾槽。上传完成时，应用校验全文并记录发布意图，磁盘线程把临时文件发布到对象目录，最后由元数据事务确认 Blob 归属。失败时根据持久确认点核对磁盘现场。

## 选择入口

| 入口 | 负责的交互 |
|---|---|
| [makeLocalContentFileFactory](LocalContentFileStore.h) | `open(lease, keys)` 返回明文或加密内容仓储，负责分块读写、封口、发布与恢复 |
| [ContentTransfer](../../../application/transfer/ContentTransfer.cc) | 组合文件仓储与只读索引，供附件下载和[预览探测及范围读取](CONTRACTS.md#预览与范围读取)共用 |
| [openSqliteContentIndex](../../persistence/sqlite/SqliteContent.h) | 按文件身份和范围取得已提交的确认点、块版本 |
| [openLocalTransferUtilities](LocalContentFileStore.h) | 查询实例卷容量及计算流式 SHA-256，不提供原始文件访问 |
| [LocalMaintenanceFileStore](LocalMaintenanceFileStore.h) | 离线观察与动作取证、隔离、原始保全、备份验证和恢复发布 |

[runtime](../../../runtime/InstanceIdentity.cc) 为每个磁盘线程独立装配文件仓储、只读索引和工具。实例 lease 与内容保护对象由外层持有，必须晚于所有借用它们的任务和句柄释放。方法同步执行，不跨文件操作持有数据库事务。仅按路径调用的 [openLocalTransferFileStore](LocalTransferFileStore.h) 供裸文件夹具使用，遇到实例标记、数据库或 pending 时拒绝打开。

路径与权限以[实例启动契约](../../InstanceStartupContract.md)为准。具体 I/O、未知效果、维护收据与制品格式见[本地文件契约](CONTRACTS.md)。离线数据库配合见 [SQLite 维护](../../persistence/sqlite/MAINTENANCE.md)。

## 修改时检查什么

[内容专项](../../persistence/sqlite/tests/SqliteContent_unittest.cc)组合真实 SQLite 与文件，覆盖尾槽、提交未知、预览的对齐定位与读取预算、跨版本页和尾块读取、句柄释放、损坏拒绝、密钥和恢复。[底层文件测试](tests/TransferFiles_unittest.cc)覆盖短 I/O、EINTR、同步故障、不覆盖发布、危险条目、目录替换、哈希和描述符寿命。[维护专项](../../persistence/sqlite/tests/SqliteMaintenance_unittest.cc)检查取消、隔离证据及恢复同步。

构建运行方式见 [BUILDING](../../../../BUILDING.md#测试)。小文件与系统调用故障测试不证明大文件吞吐或硬件掉电耐久性。
