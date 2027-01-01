# SQLite 事务与仓储契约

应用以 Store 为一个连接的拥有者，以快照或事务为一次数据库工作的边界。以修改账户为例，应用在写事务中读取账户，按预期版本更新，撤销相应 Session，再追加审计；只有所有步骤成功后才提交。仓储不独立提交，也不自行运行密码计算或文件操作。

## 打开连接与校验结构

业务写连接启用外键、WAL 和 FULL 同步，busy timeout 默认 100 ms，允许范围为 0–5000 ms。竞争超时返回可重试错误，由调用者结束当前作用域、重新读取后决定是否重试。连接、语句及事务留在同一线程，语句必须先于连接销毁。磁盘线程的在线只读连接与离线备份副本使用不同的[打开模式](SqliteConnection.h)。

[current.sql](schema/current.sql)、[history.sql](schema/history.sql)、[browse.sql](schema/browse.sql)、[deletion.sql](schema/deletion.sql)、[content.sql](schema/content.sql)、[sharing.sql](schema/sharing.sql) 和 [activity_indexes.sql](schema/activity_indexes.sql) 共同构成 schema 15 的唯一建库定义，由 [CMake](CMakeLists.txt) 合并嵌入。`createSqliteDatabase` 独占创建 0600 主库，已有空文件或伴随文件也会导致拒绝。`verifySqliteSchema` 核对 `PRAGMA user_version`、`schema_info` 中的版本及完整 DDL。实例路径与初始化顺序见[启动契约](../../InstanceStartupContract.md)。

结构校验在内存中建立参考库，比较实际表、索引和触发器的类型、名称、所属表、SQL 定义及数量，不执行待检库提供的定义文本。完整性检查要求 `PRAGMA integrity_check(1)` 只返回一行 `ok`，并通过外键检查；限制诊断数量不代表检查耗时恒定。

[结构校验器](SqliteSchema.cc)还检查[六个可查询来源](ACTIVITY.md#查询范围与分页)的 `sqlite_sequence`。每表最多一条序号记录，已分配的最高序号必须是非负整数且不小于现存最大序号。有存活行时缺少序号记录也会失败。清理后最高序号可以领先现存记录，不能按现存最大值重置。若历史和序号记录均已被外部删除，仅凭空表无法还原曾使用的最大号。

部分 CHECK 使用本模块注册的确定性、innocuous 函数，校验 UUID、登录名、显示名和密码编码形状。它们不做 I/O 或密码哈希，异常不会越过 SQLite C 边界。普通 sqlite3 工具缺少这些函数时不能完整执行相关写入或检查，不应通过禁用约束绕开错误。

## 读快照和写事务

读快照启用 query-only 并开始读事务；一致视图在第一次实际读取时建立。随后读取身份、空间、节点和额度时使用同一视图，另一个 WAL 连接的提交不会改变它。跨多个快照分页则没有同一时刻的保证。同一 Store 上的 Metadata、Transfer、Drive、Browse、AccountDeletion 和 DeletionListing 视图共用活动标记，不能相互嵌套。

写事务使用 `BEGIN IMMEDIATE`。仓储调用失败会污染事务，后续 commit 不能提交此前的局部写入。未提交事务在析构时回滚；清理失败会使连接不可继续使用。提交前还检查文件树、回收站、上传结果和 Blob 持有关系，避免仅满足外键却违反业务结构。

`CommitOutcomeUnknown` 表示 COMMIT 可能已生效。旧连接会失效，调用者应销毁旧 Store，通过新连接读取操作标识、版本和审计等权威证据。不能把未知结果解释为回滚，也不能直接重放扣账或签发凭据。事务不跨网络等待、文件工作、密码计算或 worker 等待持有。

## 批量写入的事务边界

一个批量请求按输入顺序逐个处理目标。每项沿用单项操作的写事务，在事务内重新核对操作者和目标条件，将变更及相应审计一起提交。上一项结束后才调度下一项，其他请求可能在两项之间修改数据。

| 操作 | 当前目标的事务 |
|---|---|
| 管理员注销 | 整批在事务外验密一次，每项在注销事务内复核会话、密码快照和用户版本，再受理任务并撤销目标会话和分享。 |
| 禁用账户、撤销邀请 | 沿用身份写事务。已撤销且未删除的邀请再次撤销仍成功，只保留首次撤销的审计。 |
| 删除邀请、删除上传历史 | 复核管理员权限或上传所有权及终态。仓储同事务写审计，重复删除返回 `NotFound`。 |
| [保存分享内容](#保存分享内容) | 整批只读预检后，每个所选根使用独立 Drive 写事务。复核分享范围和接收者，整棵副本、账本、目标父版本和复制审计一起提交。 |
| 移动节点、永久删除回收站条目 | 使用 Drive 写事务，按该项实际涉及的节点、引用和账目提交变更。 |
| 移入回收站、按原路径恢复 | 使用 Browse 写事务，将树变更、删除时的路径证据及相应账目一起提交。 |

例如，父目录先成功移入回收站后，下一项按子节点此时的状态判断。普通目标冲突只影响该项。若提交返回 `CommitOutcomeUnknown`，执行器停止后续目标，保留此前已确认的结果，再次访问元数据时重开连接。注销可按原用户 ID 查询永久任务，移动和回收站操作需核对当前资源状态。项间预算、断连和停机由执行器处理。[运行时设计](../../../runtime/DESIGN.md)

## 身份与账户更新

[用户仓储](SqliteUserRepository.cc) 的 `findPassword` 和 `findPasswordById` 都只读在册账户，包含已禁用账户。登录先按登录名取快照，在事务外验密，再按原用户 ID 复核，避免把同名新账户当成原账户。[登录策略](../../../domain/identity/LoginPolicy.h) 比较用户 ID、密码版本、认证 epoch、资料 revision 和启用状态。密码错误、快照缺失或复核不一致均返回 `InvalidCredentials`。

[登录用例](../../../application/identity/IdentityService.cc) 对验密通过的禁用账户另开读快照，只有复核一致才返回 `AccountDisabled`，不签发会话。启用账户在创建 Session 的写事务内完成复核。已有会话的授权仍使用下述规则。

授权读取同时核对凭据所属 Bearer/Cookie 模式、会话撤销与到期、账户启用状态和凭据 epoch。正常的无效凭据返回 `Unauthenticated`，不合法持久行返回完整性错误。用户列表按 ID seek，每页最多 200 项并多读一行判断后续页；只返回在册账户，包括停用账户和管理员。注销任务按原用户 ID 单独查询，见[账户注销持久化](ACCOUNT-DELETION.md)。

显示名和启用状态更新先比较预期 revision，再判断是否无变化或触及管理员保护。停用推进 epoch 和 revision，重新启用只推进 revision。密码更新复核账户启用状态及相关版本，即使新编码相同也按密码变更推进版本。更新时间取本次时间、创建时间和旧更新时间的最大值；无变化操作保留旧时间和版本。

邀请消费以条件更新完成，不可用结果统一为 `InviteUnavailable`；注册中的邀请消费、建用户和审计可以一起回滚。首次撤销时间稳定，重复撤销不改写历史。

身份审计使用类型化事件，不保存密码或令牌。[身份审计仓储](SqliteIdentityAuditRepository.cc)跳过前后值相同的额度设置和实际撤销数为零的事件。管理员密码重置使用本地操作者事件，actor 为空、subject 指向唯一管理员；密码、epoch、Session 撤销和事件必须同事务完成。

## 登录会话的查询与撤销

[IdentityService](../../../application/identity/IdentityService.cc) 在同一写事务中复核账户、计算固定到期时间、检查[签发名额](../../config/README.md#登录会话)、登记登录并追加 `SessionCreated`。Cookie 与 Bearer 合并计数。签发成功后才交付凭据，已有会话不会因新登录或调低上限被驱逐。

[sessions 表](schema/current.sql)以凭据摘要 `token_hash` 为主键，另有非空唯一的 `session_id`。[插入适配器](SqliteSessionRepository.cc)用 `getrandom` 独立取得 16 字节并生成规范小写 UUID v4。随机源失败或唯一性冲突使事务失败。公开标识用于选择撤销目标，鉴权始终使用凭据摘要和模式。

新会话和同事务的签发事件都必须携带[登录来源](ACTIVITY.md#登录来源与失败采样)。本人列表返回登录时的地址、可选客户端名和平台，读取到非法来源时返回 `IntegrityError`。

在[读快照](SqliteMetadataReadSnapshot.cc)的 `sessions()` 上取得 [SessionManagementReader](../../../application/ports/SessionManagementRepository.h)，写事务对应 `SessionManagementRepository`。应用和仓储在同一作用域使用同一个 UTC 时刻。仓储复核请求方凭据和账户归属，当前凭据无效返回 `Unauthenticated`。账户须启用，会话须未撤销、认证代次与账户一致且 `expires_at` 严格晚于观察时刻。

| 操作 | 行为 |
|---|---|
| `listActive` | 按 `sessions_user` 索引取本人有效登录，最多读取 129 条。按创建时间降序、同刻按 ID 升序返回，只有当前凭据对应项标为 `current`。超过 128 条、标识重复或当前项不唯一均返回 `IntegrityError` |
| `revokeOther` | 指定当前登录返回 `InvalidArgument`，退出当前登录走原有 `revoke`。他人、已失效或不存在的目标统一返回 `NotFound` |
| `revokeOthers` | 在写锁内选取除当前凭据外的全部本人有效登录，一次更新并返回实际撤销数。随后提交的新登录保留，账户认证代次不变 |
| `eraseInactive` | 按 `sessions_expiry` 的到期时间和摘要顺序删除已撤销、到期或代次失效的行。后台每批最多删除 200 条，实际扫描行数可能更多 |

一次撤销有实际变化时，应用在同一事务追加一条 `SessionRevoked`，保存撤销种类和实际数量。本人退出和单项撤销各记 1，批量撤销即使只有一项也保留批量种类，零变化不写审计。审计失败回滚撤销。若提交结果未知，用新连接重新查询，直接重放批量撤销可能误伤随后签发的登录。

[共享契约](../../../../tests/persistence_contract/SessionManagementContract_unittest.cc)覆盖排序、重开、回滚和账户隔离。[SQLite 专项](tests/SqliteSessionManagement_unittest.cc)核对索引、标识冲突、硬上限、到期边界、写锁竞争、审计失败、提交未知及备份副本。

## 空间、节点与配额

私有空间按所有者读取，账户停用不会使空间消失，也不会回退到公共空间。可访问空间列表由自己的私有空间和公共空间组成。根目录使用空名称、无父节点和初始 revision 1；插入根节点不隐式扣账，引导调用者负责初始节点计费。

普通节点读取隐藏回收站成员及其后代。路径最多 129 个节点，文件不能作为父目录。子节点按名称二进制顺序及 ID seek，单页最多 200；新文件引用只能指向 AVAILABLE Blob。父目录 revision 由调用者按操作契约推进。

额度上限更新先检查预期 revision，再判断无变化，并要求新上限不低于 used 加 reserved。逻辑空间额度、公共贡献额度和物理容量分别记账，算术溢出视为完整性错误。节点账本的 used 加 reserved 上限为 100000，charge、reserve、publish、release 不代替 Node 或 Upload 写入。调用者在同一事务中组合实体变更、计费和审计。

## 默认配额与设置版本

新成员的私有空间和公共贡献各有一组默认字节数和节点数，两组节点上限都至少为 1。[设置仓储](SqliteSettingsRepository.cc)只更新 `instance_settings`，不改已有用户的额度或预留。后续注册从当时的设置建立个人账目。

[条件更新](../../../domain/instance/QuotaDefaults.cc)先比较实例 ID 和设置 revision 组成的标签。过时标签即使提交了相同值也返回 `PreconditionFailed`。标签有效且值相同则不推进版本。实际变更时，[管理员用例](../../../application/identity/AdminResourceService.cc)在同一事务内更新四个字段、推进一次版本并追加 `QuotaDefaultsChanged` 身份审计。审计失败时整体回滚。离线修改最大用户数也会推进同一个 revision，调用者要重新读取标签。

## 邀请历史与审计

[邀请仓储](SqliteInviteRepository.cc) 为读快照的 `invites()` 提供 [InviteHistoryReader](../../../application/ports/InviteHistoryRepository.h)，为写事务提供 `InviteHistoryRepository`。创建时，[身份用例](../../../application/identity/IdentityService.cc) 在事务外生成并[加密邀请码](../../crypto/CONTRACTS.md#邀请码的认证加密)，事务内核对管理员权限、实例和密钥标识，将摘要、密文与创建审计一起提交。缺少密文时插入返回 `InvalidArgument`。

注册使用 `token_hash` 条件消费，列表和普通查询只读元信息。管理员可以回看任何未删除的邀请，包括已撤销、用尽或到期的邀请。回看不增加使用次数，也不恢复注册资格。

1. 在读快照中验证管理员权限和实例密钥绑定，通过 `history` 取得摘要和密文。记录不存在或已删除时返回 `NotFound`。
2. 释放快照后解密。再开写事务复核操作者、绑定和记录是否仍存在。期间若发生消费或撤销，返回最终事务中的最新元信息。若已删除则拒绝交付，摘要或密文变化则返回 `IntegrityError`。
3. 通过 `appendAccess` 写入 `invite_revealed` 并复核会话，确认提交后才返回原码。审计记录操作者、邀请 ID、请求 ID、动作和时间，只能证明服务端准许读取。提交结果未知时不交付明文。

管理员通过 [InviteDeletionRepository](../../../application/ports/HistoryDeletion.h) 的 `deleteInvite` 删除任意状态的邀请，包括仍可注册的邀请。删除整行、摘要、回看密文和写入 `invite_deleted` 共用一个事务。删除与注册消费由写事务串行，删除提交后不能再注册或回看。撤销只停止注册资格，保留记录和回看能力。删除不会附带撤销审计。

[快照测试](tests/SqliteReadSnapshot_unittest.cc)验证删除前的快照仍可读取原密文，新快照已查不到邀请。[删除测试](tests/SqliteHistoryDeletion_unittest.cc)覆盖消费竞争、审计失败回滚和重开后的持久状态。

## 分享范围与生命周期

[分享仓储](SqliteShares.cc)在元数据读快照上提供 `ShareReader`，在写事务上提供 `ShareRepository`。调用方在同一视图中核对身份、节点和分享。`shares` 保存所有者、创建键、节点 ID、创建时名称与类型、期限、失效事实及计数。[凭据表](schema/sharing.sql)单独保存[长凭据摘要、回看密文](../../crypto/CONTRACTS.md#分享凭据)和可选密码哈希。匿名访问资格只在服务内存中保存。

[访客用例](../../../application/sharing/VisitorService.cc)在授权快照中按分享所有者 ID 读取当前显示名，交给[脱敏规则](../../../domain/sharing/MaskedSharerName.h)生成来源提示。分享表的 `name` 是创建时的节点名。用户改名无需更新分享行，查询失败不能用遮挡字符代替。

- 创建时复核节点、期限、凭据和[两级名额](../../config/README.md#分享设置)。同一节点可以有多个分享。所有者与客户端创建键在保留的记录中唯一，仓储插入重复键返回 `ShareKeyConflict`。活动数按无失效原因且 `expires_at > now` 统计，停用账户的未到期分享仍占名额。
- `resolve` 沿目标的活动祖先链向上查找，必须同时经过分享节点和所有者的私有空间根。所有者须在册且启用，空间根自身不能分享，文件只允许 AVAILABLE Blob。范围随当前目录树变化，复制不继承分享。`children` 按名称二进制顺序、ID 升序分页，所有者列表按创建时间降序、ID 升序分页。
- 节点进入回收站或所有者开始注销时，触发器在原事务内使关联分享失效。恢复节点不会恢复分享。失效历史不阻止节点永久删除。撤销保留回看材料，删除分享则级联删除凭据。`linkAvailable` 表示有无回看材料，匿名访问仍须核对有效期、失效状态和当前范围。
- 创建、回看、主动撤销和删除分别记录 `share_created`、`share_revealed`、`share_revoked` 和 `share_deleted`。重复撤销或已自然到期不追加撤销审计。访问和下载计数达到有符号 64 位上限后停止增长。
- `maintainShares` 每批最多处理 100 条，先按失效时间和 ID 删除保留期已满的历史，再用剩余预算按到期时间和 ID 固定自然到期事实。到期即停止授权并释放活动名额，无需等待维护批次。

[分享测试](tests/SqliteShare_unittest.cc)覆盖范围、生命周期、凭据和[恢复后的历史](MAINTENANCE.md#导出规范化与恢复准备)。

## 保存分享内容

[SaveSharedBatch](../../../application/sharing/SaveSharedBatch.cc)在 `beginDriveRead()` 的同一快照核对登录会话和短期分享凭据。先通过 `ShareReader::resolve` 验证每个来源，再检查接收者的个人目标目录、所选根之间的重叠和目录循环。普通节点查询可以读到分享范围外的行，不能单独用来授权。预检不预留名额，也不写节点。

一次最多选择 100 项，合计最多 1000 个活动节点。文件、目录根、空目录各计一个节点，子树展开不受展示分页影响。预检和逐项执行分别使用 [ShareSaveBudget](../../../application/sharing/ShareSaveBudget.h)，把剩余量传给[活动树读取](#活动树读取预算)。执行时仅在提交成功后扣除本项节点数。

每项用 `beginDriveWrite()` 重新核对身份、分享范围、源树、目标和已复制节点，按本次读取的名称与版本调用 [copyAuthorizedNode](../../../application/drive/DriveService.cc)。提交前复核会话、访问期限和来源。普通复制仍由其调用方检查源空间权限。

| 保存对象 | 同一事务中的写入 |
|---|---|
| 文件 | `insertFile` 引用已有 Blob，调用方推进目标父版本并追加 `FileCopied` |
| 目录 | 调用方按父节点在前生成映射，交给[目录复制仓储](#传输策略与目录复制)写入完整子树、推进目标父版本并追加 `DirectoryCopied` |

副本使用新节点 ID，创建者和审计操作者为接收者。接收者的个人空间承担逻辑字节和节点用量，实例节点账本同步增加。复用原 Blob 和内容版本，不新增物理预留、上传记录或分享凭据，也不增加访问和下载计数。原件清理、分享撤销或源账户注销后，副本仍持有内容引用。

重名或额度不足时回滚当前项，已提交项保留。提交结果未知时停止后续项，重开连接核对持久状态。同名节点不足以确认本次保存成功，不自动重放。[真实实例测试](tests/SqliteContent_unittest.cc)覆盖并发撤销与配额下调、审计失败、提交回执丢失，以及源账户注销后的 GC 筛选与副本读取。

## 传输策略与目录复制

调用方可从任一元数据读快照取得 `TransferPolicyReader`，从写事务取得 `TransferPolicyRepository`。授权、读取实例在线默认、核对用户策略 revision 和写入共享同一事务。用户策略按在册用户 ID 读取，停用期间保留，进入注销生命周期时清除。历史审计继续引用原 ID。缺记录时返回继承值和 revision 1。清除覆盖仍保留新版本，相同值只有在版本匹配时才成功，实际变更与前后值审计一起提交。[策略适配器](SqliteTransferPolicy.cc)

账户的上传 PATCH 和下载正文并发覆盖各有独立的策略行与 revision。未设置的方向继承 TOML 账户默认值，再取该值与实例同方向上限中的较小值。账户速率按用户覆盖、实例在线默认、TOML 默认依次解析。SQL NULL 表示继承，速率 0 解除账户这一层的限制。实例分方向总速率由启动配置提供。恢复时在线策略与 revision 随数据库保留，TOML 值取自恢复配置。[配置说明](../../config/README.md)

复制目录时，在同一 Drive 写事务内用 `tree().activeSubtree` 读取源，再通过 `DirectoryCopyRepository::copyDirectory` 提交父节点在前的 ID 映射。应用检查源与目的权限，按整树向目标空间和全局节点账本计费，目标为公共空间时还要计入贡献者额度，提交前复核会话。适配器复验活动树、源及目标父版本、名称和深度，创建新节点并共享已有可用 Blob，推进目标父版本一次。源树最多 1000 个节点（含源根），复制后的深度上限为 128。读取限制见[活动树读取预算](#活动树读取预算)。活动文件引用不可用或正在删除的 Blob 时返回 `IntegrityError`，整笔事务回滚。[树仓储](SqliteTreeRepository.cc)

复制整树只追加一条类型化 Drive 事件 `DirectoryCopied{source, result}`（SQLite `kind=8`）。两个 ID 分别指向源根和副本根；事件携带操作者、请求 ID 和原始观察时间。若提交结果未知，应重开连接核对副本和审计后再决定是否重试。[审计写入](SqliteDriveAuditRepository.cc) · [类型化读回测试](tests/SqliteDrive_unittest.cc)

## 上传与物理计量

[上传仓储](SqliteUploadRepository.cc)同时实现[容量端口](../../../application/ports/UploadCapacityRepository.h)。读快照的 `userCounts` 返回本账户活动数和记录总数，查询不预留名额。活动记录包括 COMMITTING，记录总数还包括未删除的终态历史，排除仅供清理的残行。

[上传登记](../../../application/transfer/UploadService.cc)先按账户与客户端创建键查重，未删除的任务可用相同原始参数取回。新请求校验目标和权限后，调用 [activeNameExists](SqliteNodeRepository.cc) 按空间、父目录和二进制名称查 `nodes_active_name`。现有活动文件或目录同名时返回 `NameConflict`，不建立上传或预留。回收站成员不占名，登记也不锁定名称。提交发布前还要复查，发生冲突可保留 READY 任务改投。

写事务通过 `insertWithLimits` 依次检查账户活动数、实例活动数、账户记录总数和实例记录总数。默认仅限制每账户 128 条活动上传。仓储跳过值为 0 的限制，对启用的上限只探测是否已到阈值。登记失败时额度和物理预留随事务回滚。下调上限只影响新登记。

上传保留原始参数，可变目标按状态、generation 和 durable offset 条件替换。取消请求不可逆，包括 COMMITTING。停用账户时，`markUserCancellation` 在同一事务中批量标记尚未请求取消的活动记录，仅对这些记录推进 generation。进入终态释放活动名额，删除历史提交后即释放账户和实例的记录名额。

登记时固定 `idle_days` 和 `absolute_deadline`。每次更新进度后，`expires_at` 取最后进度时间加空闲期与绝对截止时间中的较早者。到期扫描排除 COMMITTING。活动和待清理扫描分别维护创建时间与 ID 游标。进入终态时固定 `forget_after`，等于终态时间加当时的保留期。[期限计算](../../../domain/transfer/TransferPolicy.cc)

`pruneExpiredHistory` 只删除已到 `forget_after` 且 `cleanup_pending=0` 的终态记录，可限定账户，按最早清理时间和 ID 分批删除。记录总数满额时，调用方先结束失败的登记事务，再用独立短事务清理合格历史，提交后重新检查登记条件。

### 删除上传历史

通过 `uploads()` 借用[删除端口](../../../application/ports/HistoryDeletion.h)。[deleteHistory](SqliteHistoryDeletion.cc) 只接受本人的终态记录，活动上传返回 `UploadStateConflict`，他人、缺失或已删除的记录返回 `NotFound`。删除、释放两级记录名额、写 `upload_history_deleted` 和保存防重证据同事务提交。提交结果未知时重开连接查证据。

| 删除时的责任 | 持久结果 |
|---|---|
| 无待清理文件 | 立即删除上传主行。已发布的节点、Blob 和内容计费保持不变 |
| `cleanup_pending=1` | 保留原代次、内容归属和物理预留。文件删除及目录同步确认后按原代次结算，清除标志时[触发器](schema/history.sql)在同一事务删除残行 |

`upload_deletions` 仅保存用户、客户端创建键、上传 ID、删除时间和原 `forget_after`。登记前及写事务内检查 `deletionByKey`，只要证据仍在，同键同参或异参均返回 `UploadKeyConflict`。即使到期也要等文件责任解除且证据清理提交后才能复用。`pruneDeleted` 与 `pruneExpiredHistory` 共用[巡检预算](../../../application/transfer/TransferRecovery.cc)。全实例最多保留 100 万条防重证据，满时先尝试清理至多 200 条，仍满返回 `Retryable` 并回滚。注销有独立的[按账户遗忘流程](ACCOUNT-DELETION.md#阶段推进)。

### 上传计量

逻辑配额按原文长度 `N` 和一个节点预留。物理账本分开记录已计费量和预留量，按 [contentCharge](../../../domain/transfer/Content.cc) 计算。加密内容的块数 `K = ceil(N / 32768)`，以下各项单位为字节。

| 项目 | 明文 | 加密 |
|---|---|---|
| 封口后文件长度 F | N | 176 + N + 40 × K |
| 块版本净长度 I | 0 | 24 × K |
| 发布后保留 C | N | F + I |
| 登记预留 R | N | C 加旧尾槽余量。N ≤ 1 时余量为 0，否则为 40 + min(32767, N − 1) |

发布时扣除完整 R，只增加 C。复制共享 Blob，不重复计费。SQLite 页、WAL 和文件系统分配取整不计入 C，登记仍须检查磁盘余量和未写入的预留。超预算时仍允许读取与清理。COMPLETED 的 Node/Blob ID 只记录历史结果，永久删除时写入 `result_deleted_at` 并推进 generation。

## 内容确认点与只读索引

[内容仓储](SqliteContent.cc)与上传、Blob 仓储共用写事务。`content_binding` 保存实例内容模式与密钥标识。`contents` 按独立 `ContentId` 记录声明长度、已确认偏移、活动尾槽、封口摘要和预留量，只能归属于一条上传或一个 Blob。`content_versions` 按每页最多 128 个块版本保存，加密块的每个版本为 24 字节。提交时延迟外键校验归属、长度、偏移和摘要的对应关系。

| 事务 | 必须一起完成的变化 |
|---|---|
| 新登记 | 插入上传，`registerContent` 建立零偏移确认点，预留配额、节点和物理容量 |
| PATCH 确认 | `confirmPatch` 按旧代次和偏移更新版本增量与尾槽，条件替换上传并推进偏移。只有明确提交成功才能交给磁盘线程[清理旧槽](../../storage/local/CONTRACTS.md#确认一次-patch) |
| 校验 | 摘要匹配时 `confirmSeal` 与 READY 一起提交。预期摘要不符时保存实际摘要、FAILED、`ChecksumMismatch` 和清理责任，释放逻辑及节点预留并写失败审计，不登记成功封口 |
| 发布 | 插入 Blob，`publishContent` 转移内容归属，建立文件节点、结算账目并写完成状态及审计。版本页无需复制 |
| 终态清理 | 取消、到期或校验失败仍保留内容及物理预留。文件清理确认后才调用 `releaseContent`、解除清理责任和释放预留 |

每个磁盘线程通过 [openSqliteContentIndex](SqliteContent.h) 独占一条在线只读 WAL 连接。`checkpoint` 和 `versions` 各自建立短快照，复核内容绑定，返回自有值后不再持有事务。尚未完成数据库发布的对象也可能由上传持有。索引按持久归属解析，不能仅凭文件已改名就认定发布完成。不同调用之间允许出现新提交，调用者须保持上传独占或对象读取资格。

## 活动树读取预算

[activeSubtree](SqliteTreeRepository.cc)接收 [QueryBudget](../../../domain/drive/TreePolicy.h)。递归查询从选中根开始，按 `nodes_parent(parent_id, id)` 查找首个孩子和下一个兄弟。起点不带父 ID，避免读到所选根的兄弟。宽目录也能逐步展开。结果按节点 ID 排序，不能假定父节点在前。

| 调用条件 | 返回行为 |
|---|---|
| 未指定 `activeTreeLimit` | 通用树操作最多读 1001 项，第 1001 项是超限证据，不能用作完整树写入 |
| 指定 1～1000 的 `activeTreeLimit` | 恰好达到上限返回完整树，多取一项确认超限后返回 `TreeLimitExceeded`。剩余量为零时调用方直接停止，越界参数返回 `InvalidArgument` |
| 候选、指令或耗时预算耗尽 | 返回 `QueryLimitExceeded`。候选数和业务上限相同时，候选超限优先 |

SQL 最多返回候选上限和本次业务上限中较小者再加一项。`trashSubtree` 不按分享剩余量收紧。[Drive 测试](tests/SqliteDrive_unittest.cc)直接检查宽目录、一项余量、千项边界和失败事务。

## 文件树、回收站与搜索

树操作先枚举完整成员，再复验成员、版本、拓扑和内容。单次整树写操作最多 1000 个节点。move 只推进源和不同的直接父目录，移入回收站和恢复推进全部成员及直接父目录；无变化不更新时间。节点删除、额度释放、无引用标记和审计由调用者组合，仓储不隐式重复扣账。

私有回收站只对所有者可见；公共空间普通成员只看到全树由自己创建的条目，管理员可见全部。列表按删除时间和 ID seek，可按根过滤，到期候选单页最多 16。提交前复验成员归属、根/父关系、可达数、节点数、字节数和创建者摘要，拒绝部分移入、部分恢复或孤立条目。

搜索使用字面、区分大小写的 UTF-8 匹配，不拼接 LIKE；同时检查空间和活动祖先。查询预算限制 100000 个候选、100 ms 单调耗时及 10000000 条 VM 指令，每 1000 条指令检查。退出时解除 progress handler；超限返回 `QueryLimitExceeded`，不给部分页面或游标。这是工作预算，不是硬实时保证。

## Blob 生命周期与损坏证据

新 Blob 必须是 AVAILABLE、revision 1，且 `unreferencedAt` 为空；非法输入导致事务失败，不会被静默改写。合法历史无引用对象仍可读取，最后引用移除后的 `markUnreferenced` 才建立首次无引用时间。

引用从实际 Node 和持有内容的 Upload 查询，COMPLETED 上传历史不持有内容。AVAILABLE 对象新增引用时清除无引用标记。无引用满 24 小时后，`markDeleting` 按版本再次确认没有持有者。DELETING 意图不可逆，候选及重试每页最多 16 项。确认文件删除后，在同一事务中调用 `releaseContent(BlobId)` 释放内容及版本页，删除 Blob，释放保留量并追加审计。

UNAVAILABLE 保留内容身份、损坏证据及 `charged_bytes`，禁止新引用并退出普通 GC。缺失对象仍按 C 计费，有实测长度时按 `max(F, 实测长度) + I` 计费。最后引用移除不能抹去证据。物理总计费还包括独立隔离条目。DELETING 属于待回收子集，零字节对象也计入个数。详见[维护契约](MAINTENANCE.md)。

记录更新时间可按旧记录下界归一化；认证、到期、宽限和审计观察时间使用原始 UTC。不要将仓储的局部时间保护解释为系统时钟单调。

## 展示分页与内部枚举

可排序业务列表由 [ListingReader](../../../application/ports/BrowseMetadataStore.h) 提供，具体排序见 [Browse 查询](BROWSE.md)。`listChildren`、`users().list` 和 `uploads().list` 仍用于启动树遍历、账户额度和上传结果对账。`uploads().list`、`findByClientId` 和展示列表排除已删记录。按 ID 的 `find` 保留待清理残行，业务查询必须在同一快照核对所有者和 `deletionById`。内部恢复仍可按原 ID 和代次核对文件责任。`uploads().scan`、`trash().expired` 及 Blob 扫描保留各自清理顺序与资格条件。

`tree().restore` 是事务内的树更新原语，原路径恢复仍使用它；路径查找、补建父目录、额度及审计由应用在同一 BrowseTransaction 中组合。
