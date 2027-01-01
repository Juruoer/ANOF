# 运行时装配与调度

runtime 把应用用例、具体适配器和 HTTP 入口装配为可启动、可停止的服务。数据库、密码和文件工作在有界 worker 中执行，完成结果返回所属 EventLoop；HTTP 线程不等待这些阻塞工作。

例如创建目录时，HTTP 层提交一个命令，runtime 将它交给元数据线程执行，收到结果后再回到事件循环发送响应。上传和登录需要多个阶段，runtime 还负责在这些阶段之间保留任务状态，并在请求取消后完成必要清理。

## 主要组件

| 组件 | 职责 |
| --- | --- |
| [InstanceServer](InstanceServer.h) | 实例准备后的服务装配、监听与停止协调 |
| [MetadataExecutor](MetadataExecutor.h)、[IdentityExecutor](IdentityExecutor.h)、[DriveExecutor](DriveExecutor.h) | 元数据、身份和文件管理调度 |
| [AdminResourceExecutor](AdminResourceExecutor.h) | 管理注册默认配额，读取管理员概况、实时传输占用、[安全记录、管理审计和存储明细](DESIGN.md#事件与存储查询) |
| [ShareExecutor](ShareExecutor.h) | 分派分享管理、访客兑换和保存副本，通知访问与下载计数 |
| [HistoryDeletionExecutor](HistoryDeletionExecutor.h) | 将上传和邀请的记录删除分别交给浏览和身份执行器 |
| [BrowseExecutor](BrowseExecutor.h) | 复用元数据队列执行浏览、上传记录删除和原路径恢复 |
| [DiskExecutor](DiskExecutor.h)、[UploadExecutor](UploadExecutor.h) | 上传、下载、预览探测和取消后的文件清理 |
| [TransferRateBucket](TransferRateBucket.h) | 按方向分配实例与账户带宽，在等待的账户和流之间轮转 |
| [MaintenanceExecutor](MaintenanceExecutor.h)、[BlobAccessRegistry](BlobAccessRegistry.h) | 有界过期清理与内容读删互斥 |
| [InstanceMaintenance](InstanceMaintenance.h)、[OfflineRecovery](OfflineRecovery.h) | 离线维护装配与单项恢复 |
| [LogSink](LogSink.h)、[AuditRetentionExecutor](AuditRetentionExecutor.h) | 有界诊断输出与审计保留 |

应用通过[类型化端口](../application/ports/README.md)表达任务，transport 负责 HTTP 映射。具体资源由实例装配创建；组件不自行决定用户权限或重试未知提交。

批量写入在事件循环上只接纳一次。身份执行器处理批量注销、禁用和撤邀，文件执行器处理节点和回收站操作。每完成一个目标，执行器回到事件循环，再决定是否派发下一项。这样同一批里的其他目标不会占满元数据队列，也能在两项目标之间响应断连、停机或五秒执行预算。[文件批量执行](DriveBatchExecutor.cc) · [身份批量执行](IdentityExecutor.cc)

续传中断后如何判断哪份尾块有效，见 [PATCH 的确认点](DESIGN.md#patch-的确认点)。下载如何避免读取途中对象被删除，见[下载的读取资格](DESIGN.md#下载的读取资格)。 分享保存为何分多次提交，见[分享访问与下载](DESIGN.md#分享访问与下载)。

## 生命周期

启动先持有实例锁、验证配置与数据、完成必要恢复，再开放监听。账户注销可以在服务就绪后继续；上传执行器按持久任务清理剩余文件和私有树，具体顺序见[账户注销与传输恢复](DESIGN.md#账户注销与传输恢复)。停止先关闭准入，等待 HTTP 清理、任务完成回调与 worker 退出，最后释放实例锁。取消请求不等于磁盘或事务已经结束，相关资源必须保留到实际工作结束。

离线命令按次装配。[InstanceMaintenance](InstanceMaintenance.cc) 先取得已有实例锁，按配置和格式标记核对内容绑定，加载邀请与分享保护对象，再创建检查、修复和快照适配器。检查只从捕获副本读取 SQLite 数据。按路径顺序重新取得源锁时，再次验证密钥。命令结束后，适配器和密钥先于实例锁释放。恢复命令改用目标配置提供的密钥，只有备份验证通过后才创建目标暂存目录。

扩展时需要遵守的队列容量、回调所有权、恢复顺序和停止屏障见 [运行时设计](DESIGN.md)。运行服务与运维命令见 [本地运维命令](../../apps/anof/README.md)。

## 验证

[集成测试](../../tests/integration/CMakeLists.txt)覆盖调度、队列饱和、取消、未知提交、真实 HTTP、恢复和进程停止；执行入口见 [测试说明](../../tests/README.md)。各类测试的具体范围在设计文档中列出。
