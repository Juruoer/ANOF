# 实例路径、初始化与启动契约

一个实例把元数据、上传暂存和不可变内容放在同一私有目录中。服务启动和离线维护先取得该实例的排他锁，再读取配置和数据库；锁持续到所有文件句柄、数据库连接及使用它们的任务结束。本页是这些路径和权限规则的主要参考，供维护者修改启动、初始化及文件适配器时核对。

[prepareContentInstance](../runtime/InstanceInitialization.cc) 取锁并加载 TOML 后，通过 [protectInstance](../application/ports/ContentStore.h) 核对格式标记、数据库中的实例 ID 和内容绑定，再按该绑定加载保护对象。即使没有上传过任何文件也要完成这项核对。随后验证已引导状态和账目，成功才将锁、配置及保护对象交给 [runtime](../runtime/DESIGN.md)。

## 实例布局

实例格式与 SQLite schema 均为 **15**。以下路径相对实例根目录。加密实例的内容主密钥由部署者单独保管，位于实例目录之外。

```text
<instance>/
  .anof/
    instance.lock
    invite.key
    share.key
    config.toml
    instance.json
    metadata.sqlite3
    metadata.sqlite3-wal / metadata.sqlite3-shm  （存在时）
    initialization.pending                     （初始化未收尾时）
    uploads/<UploadId>.part
    uploads/<UploadId>.part.a / .part.b         （加密上传的尾槽，按需存在）
    objects/<BlobId 前两位>/<BlobId>
    quarantine/<QuarantineId>
```

初始化、启动和离线检查使用同一组[格式常量](../domain/instance/InstanceFormat.h)。SQLite 同时核对 `user_version`、`schema_info` 和表、索引及触发器的实际定义。改动 DDL 时核对[建库与校验](persistence/sqlite/CONTRACTS.md#打开连接与校验结构)，不能只修改版本号。

[产品备份清单](storage/local/internal/BackupEncoding.cc)记录 `backup_format=3`、`schema=15`、`format=15` 及内容绑定。[检查报告和修复计划](../domain/instance/InstanceFormat.h)仍用格式 2，记录实例和数据库版本 15。遇到不匹配的实例、初始化标记或备份时保留现场，不自动迁移。[恢复](storage/local/CONTRACTS.md#备份与恢复发布)保留内容密钥绑定，分别生成新的邀请密钥和分享密钥。

业务打开和普通启动不创建缺失数据库、不升级或静默重置数据。格式不支持时拒绝打开，不能删除标记或手工改版本号来绕过检查。

## 路径和权限

实例根必须是非空绝对路径，不含 NUL 或 `..` 组件。`.` 和重复分隔符可以规范化；逐级使用目录描述符、`openat`、`O_DIRECTORY` 和 `O_NOFOLLOW` 检查，不调用会跟随符号链接的 canonical 解析来放行路径。

“服务账户”指进程的有效 UID。权限按下表检查，不在失败后自动 chmod：

| 对象 | 所有权和权限 |
|---|---|
| 实例根、`.anof`、内容目录及对象分片目录 | 服务账户所有，恰好 0700，无特殊权限位；内容布局要求同设备 |
| 实例外祖先目录 | root 或服务账户所有，无 setuid/setgid，不允许 group/other 可写；root 所有且带 sticky 位的共享目录是例外，例如 `/tmp` |
| 锁、邀请密钥、分享密钥、主数据库、存在的 WAL/SHM、可写内容文件 | 服务账户所有的单链接普通文件，恰好 0600，无特殊位 |
| 只读配置和格式文件 | 同样要求单链接普通文件，允许 0400 或 0600 |

普通启动要求实例根和 `.anof` 已存在；初始化只接纳调用者已创建的空 0700 根目录。`uploads`、`objects`、`quarantine` 与 `.anof` 必须位于同一设备，防止把原子移动依赖变成跨文件系统复制。

[InstanceFiles](system/internal/InstanceFiles.cc) 先用 `O_PATH|O_NOFOLLOW` 检查普通文件，再以 `O_NONBLOCK|O_NOFOLLOW` 打开并比较设备号/inode，避免打开 FIFO 或设备产生阻塞、副作用。文件名必须是单个安全组件；符号链接、硬链接别名、目录和特殊文件均拒绝。描述符设置 close-on-exec，由 RAII 关闭；Linux close 遇到 EINTR 不重试，以免误关已复用的描述符。

目录描述符稳定的是已经打开的对象，并不能禁止同 UID 或特权程序替换绝对路径。整个持锁期间，服务账户及特权主体都不得重命名或替换实例树、锁和数据库。文件系统权限隔离其他账户；这里不承诺抵御绕过协议的同 UID 恶意修改，也不提供 NFS/SMB 锁行为保证。

## 锁如何取得和释放

[LinuxInstanceLock](system/LinuxInstanceLock.cc) 对固定的 `.anof/instance.lock` 使用 `flock(LOCK_EX|LOCK_NB)`。竞争立即返回 `Conflict`，不等待或循环重试。普通 acquire 在缺锁文件时可以独占创建；已有文件不截断、不替换、不 unlink。创建不修改进程 umask；若 umask 使权限不符合约定，保留现场并失败。

初始化重开和离线 `acquireExisting` 只打开已有锁，不补建源锁文件。获锁后复验固定名称仍指向持有的 inode。lease 独占根目录、`.anof` 和锁描述符，provider 可以先销毁；lease 析构关闭资源而不删除锁文件。

`flock` 是建议锁，服务与维护工具必须共同遵守。fork 会继承描述符并可能延长锁寿命，所以服务持锁期间不 fork；独立进程测试先关闭继承副本或 exec。仅收到 runtime 的 Stopped 通知不能释放锁，应等全部使用者清理完成并销毁实例资源。

## 初始化文件与数据库如何衔接

[makeLinuxContentInitializer(configuration)](system/LinuxInstanceInitializer.cc) 在创建前核验内容配置与绑定，创建 `.anof`、稳定锁和 pending，并创建、核验和同步三个内容目录。已有 `.anof` 返回 `AlreadyExists`。`InitializationLease` 独占实例锁，析构不会删除半成品。续作使用无参数重载打开已有 pending，不能用它创建实例。

一次初始化按以下顺序完成：

1. 创建稳定锁并持久化 pending 后，初始化器独占创建并同步邀请和分享密钥，再交回 InitializationLease。调用者写出完整配置。新 lease 只允许成功写一次；`openPending` 重开后不能改写配置。
2. [makeSqliteContentBootstrap](persistence/sqlite/SqliteInstanceBootstrap.cc) 独占建库，再用一个业务事务写入实例设置、内容绑定、邀请及分享密钥标识、管理员、空间及根节点、配额、账本和初始化审计。
3. 引导提交并验证完成后，关闭 SQLite 连接并同步数据库及目录。数据库成功不代替文件同步。
4. `publishFormat` 复验配置与内容目录，发布 `instance.json`；最后 `clearPending` 核对身份并删除 pending、同步目录。

[邀请密钥](system/LinuxInviteKeyStore.h)和[分享密钥](system/LinuxShareKeyStore.h)各自使用独立的 32 字节随机值，文件必须由服务账户持有、单链接且权限为 0600。初始化使用同目录临时文件，先同步文件，再以不覆盖方式发布并同步目录。发布结果未知时保留现场。重开 pending 只允许核验既有密钥，不能补钥。引导事务把实例相关的密钥标识分别存入 `invite_key` 和 `share_key`。收尾和普通启动都要核对绑定，即使没有邀请或分享也能识别换钥。

schema 创建和业务引导是两个事务。引导失败保留文件和 pending，不自动重做。`verifyComplete` 用于核验同一初始化操作已经提交的精确初始状态，不重新哈希密码、不补记录、不重复计费。[初始状态检查](persistence/sqlite/SqliteInitializedState.cc)要求登录会话、分享、上传删除证据、分享和 Browse 审计均为空，同时核对初始账户、空间、根节点和账本。传输策略、策略审计和用户数上限审计也应为空，此时从配置取得传输默认值。通过后仍需发布格式和清除 pending。不能用普通业务 Store 代替这个收尾验证。

### 文件表示

初始化写出 0600、单链接文件。配置最多 65536 字节，初始化写出完整的 `[content]`、`[sessions]` 和 `[sharing]` 表。续作时缺少字段会失败，普通启动和恢复输入的缺省规则见[配置来源](config/README.md#不同来源的配置要求)。

`initialization.pending` 最多 4096 字节，精确包含七个字段。`version` 是初始化协议版本。下面是明文实例的示例。

```json
{"version":1,"operation_id":"12345678-1234-4234-8234-123456789ab1","instance_id":"12345678-1234-4234-8234-123456789abc","target_schema":15,"target_format":15,"content_format":0,"key_id":null}
```

`instance.json` 同样最多 4096 字节，精确包含四个字段。

```json
{"instance_id":"12345678-1234-4234-8234-123456789abc","format_version":15,"content_format":0,"key_id":null}
```

两个标记中的 `content_format` 和 `key_id` 必须与数据库 `content_binding` 匹配。明文使用 0 和 null，加密使用 1 和 64 位小写十六进制[密钥标识](crypto/CONTRACTS.md#内容密钥与身份)。标记中没有密钥原文或路径。

[解析器](system/internal/InitializationFiles.cc)要求小写规范非 nil UUID 和整数版本，拒绝 BOM、重复或未知字段、错误类型、越界数字和尾随 JSON。初始化区分 `UnsupportedFormat` 与格式损坏。普通启动不能仅凭标记推断数据库已引导或内容完整。

文件通过同目录、带 operation ID 的临时名独占创建，完整写入并 fsync，以 `renameat2(RENAME_NOREPLACE)` 发布，再同步 `.anof` 和根目录。`publishFormat` 可复用同一操作留下的完整匹配临时文件或已有匹配格式；不覆盖不匹配或损坏文件。每次写操作复验目录、锁和 pending 身份，清除 pending 前复验配置和格式。

rename/unlink 已发生但同步无法确认时，返回带阶段的 `PublicationOutcomeUnknown`。现场可能已经改变，不能解释为回滚，也不能以删除临时文件或标记来“重试”。数据库的 `CommitOutcomeUnknown` 则需要重新查询引导证据；两种结果分别处理。

## 普通启动验证到哪里

[带保护对象的实例维护](persistence/sqlite/SqliteInstanceMaintenance.cc)和业务 Store 共用 [openVerifiedContentConnection](persistence/sqlite/SqliteInstanceFiles.cc)。它拒绝 pending，复核持锁路径、格式、数据库身份和内容绑定，检查 [schema 和审计序号高水位](persistence/sqlite/CONTRACTS.md#打开连接与校验结构)、外键、引导记录、空间根、额度、密码编码预算、内容归属、块版本及账目。注销中的账户仍须保有私有空间，注销完成后检查历史身份与任务。已过保留期的初始化审计可以被清理。

启动时还要核对 `invite.key`、`share.key` 与数据库中的实例身份和密钥标识。分批认证[邀请](persistence/sqlite/internal/InviteEvidence.cc)及[分享](persistence/sqlite/internal/ShareEvidence.cc)的回看密文和摘要，包括已经失效但仍保留凭据的记录。恢复产生的分享历史必须没有凭据。密钥缺失、被替换或认证失败均阻止启动，不能通过生成新密钥绕过检查。

若 `schema_info.version` 高于当前版本，启动校验返回 `IntegrityError` 并保留库中的版本值。此边界由[实例维护测试](persistence/sqlite/tests/SqliteInstanceMaintenance_unittest.cc)覆盖。

[持锁连接](persistence/sqlite/SqliteInstanceFiles.cc)在 SQLite 打开前后核对主文件的设备号、inode、伴随文件和锁身份。使用既有绝对文件名保持 WAL/SHM 命名关系。绑定读取使用只读 WAL 连接，不能忽略尚未 checkpoint 的提交。启动校验用的连接在返回前关闭，业务线程自行打开连接。避免在 SQLite 持有进程级 POSIX 锁时另开再关闭主库文件描述符。

这种检查可能触发 SQLite 的 WAL/SHM 管理，不能当作源文件字节不变的检查工具。需要保留损坏源原样时，使用[离线捕获](system/README.md#离线获取和捕获)，只在副本打开 SQLite。

结构维护允许可解释的待恢复上传和超预算状态。[上传恢复](../application/transfer/TransferRecovery.cc)还要核对维护状态、隔离证据、上传确认点和删除意图，按[文件恢复规则](storage/local/CONTRACTS.md#确认一次-patch)处理可恢复内容并复核账本。未完成离线维护或无法确认内容时不能进入正常服务。

启动对账在同一读快照中按空间和公共贡献者汇总活动上传的逻辑预留，终态待清理上传只计入物理预留。每个回收条目展开一次，按节点 ID 保存成员信息，供已完成上传逐条核对结果。对账结束即释放这些信息，在线[存储组成查询](persistence/sqlite/ACTIVITY.md#存储组成)按请求重新读取。

## 错误与实现入口

普通启动的根参数错误为 `InvalidArgument`，必需文件缺失为 `NotFound`，路径/权限/身份/格式损坏为 `IntegrityError`；内核锁竞争为 `Conflict`，SQLite 有限等待后的竞争为 `Retryable`。配置语法或值错误为 `InvalidArgument`。ENOSPC/EDQUOT 映射为 `StorageFull`，未分类系统故障为 `InternalError`；错误不携带配置、密码或 SQL 诊断内容。

初始化接口使用独立的 `InitResult` 和 `InitStage`，区分 `AlreadyExists`、`Busy`、`IncompleteInitialization`、`UnsupportedFormat` 及未知结果，不能把它们机械替换成普通启动错误码。端口与所有权定义见 [InstanceInitialization](../application/ports/InstanceInitialization.h) 和 [InstancePreparation](../application/ports/InstancePreparation.h)。

维护上述行为时，重点查阅[锁测试](system/tests/InstanceLock_unittest.cc)、[文件初始化测试](system/tests/InstanceInitializer_unittest.cc)、[数据库引导测试](persistence/sqlite/tests/SqliteInstanceBootstrap_unittest.cc)、[准备流程测试](persistence/sqlite/tests/InstancePreparation_unittest.cc)及[初始化中断/并发测试](persistence/sqlite/tests/SqliteM2Boundaries_unittest.cc)。它们分别检查文件、事务和持锁移交，不互相替代。
