# SQLite 离线维护

离线维护将“看到什么”“准备改变什么”和“已经完成什么”分别保存。典型修复先持有实例锁，捕获检查副本并生成计划；随后在数据库中提交动作意图，在事务外操作文件，再以新的事务核验收据、更新计费并追加审计。检查、修复和备份的业务编排由应用服务负责，本目录提供数据库适配器。

## 离线调整用户数上限

[makeSqliteOfflineUserLimit(keys, options)](SqliteOfflineUserLimit.h) 借用保护对象，明文和加密实例使用同一入口。每次查询或修改都用传入的 lease [核对实例、数据库、内容绑定、账目、邀请及分享密钥](SqliteInstanceFiles.cc)，随后在同一连接上开始用户上限事务。错钥时不写设置或审计。`instance_settings.max_users` 初始化默认 10，范围 1～10000。读取时在同一快照取得上限和占用数。在册管理员和停用账户占用名额，注销中和已注销账户不占用名额。

设置时在写事务内重新统计占用。低于占用数返回 `UserLimitBelowOccupancy`，等于当前上限时返回 `changed=false`。实际变更按旧 revision 条件更新，推进版本，并在同一事务向 `user_limit_audit_events` 写入操作 ID、`local_operator`、新旧上限和时间。提交结果未知时，重新打开实例核对持久状态。

## 检查捕获副本

[SqliteMetadataInspection](SqliteMetadataInspection.h) 只接受[离线捕获副本](../../system/README.md#离线获取和捕获)，允许 SQLite 在副本中恢复日志，再进入 query-only 快照。除结构、外键、树归属和账本外，还核对内容绑定、上传与 Blob 的归属、确认偏移、封口和版本页。文件检查通过该 Reader 读取同一副本的内容证据，区分[快速与完整检查](../../storage/local/CONTRACTS.md#离线维护文件)。

打开 Reader 前核对格式和数据库实例身份，identity 返回自有缓存，不因 getter 调用顺序重复增加 finding。上传历史按主键顺序分批核验，每批最多 200 条，续页从上一批末尾 ID 之后开始。完整检查允许随时取消，合法上传记录总数没有上限。对象、隔离条目和维护运行也按 ID 分页；坏行、错误格式或预算耗尽产生 findings/incomplete，不能当作健康结果。

[修复摘要](internal/RepairInvariant.cc)核对格式 2 计划和检查时的内容绑定，只归一化计划允许变化的行和字段。上传发布的父 revision 按已完成上传数归一化，防止把计划自身的正常发布误判为外部修改。默认遍历全部参与摘要的行。配置的指令或时间预算耗尽时返回 `CheckIncomplete`，只有完整遍历后才给出摘要。

快速和完整检查都在私有副本上核对实例身份和密钥标识。[邀请校验](internal/InviteEvidence.cc)和[分享校验](internal/ShareEvidence.cc)每页最多读取 64 条，结束读事务后逐条认证回看密文并复核摘要。失效记录只要仍保存凭据就必须通过认证。恢复产生的分享历史必须有失效事实且无凭据。认证失败会使报告不完整并阻止生成修复摘要。原始副本的数据库和 WAL 可能含有加密记录，密钥文件留在持锁源实例。

完整检查还要核对[上传删除证据](CONTRACTS.md#删除上传历史)。已删除但仍有文件清理责任的上传应保留内容和预留。清理完成后可以只剩防重证据，不能据此补建上传或重复释放预留。

## 修复意图、文件收据与提交

[SqliteMetadataRepair](SqliteMetadataRepair.h) 在已有 lease 下打开，不建 schema，也不自动恢复动作。Session 必须比事务活得更久。写事务可一起推进动作、调整账本和写入 local_operator 审计，失败污染与 RAII 回滚遵循[普通事务规则](CONTRACTS.md#读快照和写事务)。

动作只按 Prepared → Applied → Verified 推进。收据必须匹配实例、run、plan、计划摘要、action 及推进前 revision，并符合新读取的文件事实；不能仅凭旧收据继续推进。`verifyCompletedAction` 在只读事务中复验持久动作与当前后置条件。文件取证和同步必须在写事务外完成，文件规则见[本地维护文件协议](../../storage/local/CONTRACTS.md#离线维护文件)。

隔离从 PREPARED 转为 HELD 时，同事务保存目标的新文件证据，包括 rename 后的 ctime；原始证据仍在动作计划中。两种状态都只计费一次。物理账本等于 Blob charge 加隔离 charge；异常对象保留责任，不能因失去最后引用而自动释放。已证实的超预算状态允许读取和修复。

提交未知时关闭 Session，用新连接读取持久状态；不能重复计费或凭失败返回认定意图不存在。启动的结构检查与内容恢复分工见[实例启动契约](../../InstanceStartupContract.md)：未完成离线运行及变化的隔离证据必须阻止进入正常服务。

## 调用上下文与取消

Reader、RepairSession 和事务只保存创建时 operationId 的值，不保留 `MaintenanceContext` 或取消标志引用。每次方法都检查本次操作 ID，再检查本次取消；错误 ID 优先于取消，入口拒绝不消费分页位置，也不新增损坏 finding。SQLite progress handler 只在当前调用栈借用标志，所有退出路径都解除回调。

Reader 的扫描一旦被中断，调用者必须重新打开 Reader。事务内任一写调用或 commit 失败，包括入口拒绝，都禁止提交先前写入；析构回滚不依赖取消。提交前同步钩子在完整性复验后、COMMIT 前检查取消，并在实际提交或失败清理前移除进度回调。COMMIT 开始后的迟到取消不得覆盖真实成功或未知结果。

## 导出、规范化与恢复准备

[SqliteMetadataSnapshot](SqliteMetadataSnapshot.cc) 借用内容保护对象并使用显式密码编码预算。导出前验证源实例的内容绑定、邀请和分享的密钥绑定与记录，防止规范化掩盖损坏。随后用 SQLite Backup API 导出到目标 staging，每次复制 128 页。导出失败或取消后保留现场，不能假定文件不存在。

规范化只修改副本。验证内容归属后，删除上传和无节点引用 Blob 对应的内容行，级联清除其版本页。开启安全删除，清除会话、邀请、上传及其防重证据、邀请和分享密钥绑定、分享凭据（摘要、回看密文和密码哈希）、无引用 Blob、隔离及维护运行记录，再重算账本。保留活动树、回收站、被引用 Blob 的内容身份与版本、账户及密码编码、注销任务、历史身份、分享历史与审计。默认配额、用户上限、在线传输策略及版本随数据库保留。继承 TOML 的字段取自[恢复配置](../../config/README.md#初始化和恢复写入)。

备份容器版本与内嵌数据库版本分别校验，具体组合见[实例启动契约](../../InstanceStartupContract.md)。`verifyBackup` 要求 `sessions` 为空，包括已撤销或过期的记录。源实例的登录不受影响。恢复后用户须重新登录，后续签发使用目标配置中的[会话策略](../../config/README.md#登录会话)。[会话专项](tests/SqliteSessionManagement_unittest.cc)检查源库和副本，[维护测试](tests/SqliteMaintenance_unittest.cc)核对新目录中的配置与会话表。

恢复清理中的账户时，应用读取原任务的阶段，按副本中剩余的责任继续处理。详见[注销任务的格式与恢复](ACCOUNT-DELETION.md#格式与恢复)。UNAVAILABLE 对象、被节点引用的非 AVAILABLE 对象或未完成维护运行阻止规范化，不会通过备份掩盖异常。

规范化提交后用 `VACUUM` 重建副本，清除空闲页残留。验证副本时复核 schema、已引导状态、账本和应清空的记录。随后截断 checkpoint、转为 DELETE 模式、关闭数据库，确认无伴随文件并同步后计算摘要。此时分享记录均标记为备份来源，目录中不得含 `invite.key`、`share.key` 或各自的 `.pending` 文件。规范化副本不能作为普通实例直接启动。

`prepareRestore` 再次验证副本，核对实例 ID、格式 3 清单中的数据库大小与摘要，以及原内容密钥绑定。[两个密钥仓储](../../system/README.md#邀请与分享密钥的创建和加载)要求暂存目标持有匹配的 `restoreManifest`。新邀请和分享密钥分别持久化后，SQLite 切换到 WAL，在同一事务中插入新绑定并[转换分享历史](../../../application/ports/ShareMaintenance.h)。

| 备份中的分享 | 恢复后的失效事实 |
|---|---|
| 已记录失效原因和时间 | 原样保留 |
| 捕获或恢复时已到期 | 固定为自然到期，时间为原 `expires_at`，即使时钟回拨也不重新开放 |
| 其余仍有效的分享 | 标记为恢复失效，时间取恢复时刻且不早于创建时间 |

已[保存到个人空间的副本](CONTRACTS.md#保存分享内容)按普通节点随备份保留。多个节点引用同一个 Blob 时，备份只复制一份对象。恢复后，接收者通过自己的节点访问内容，无需原分享凭据。

恢复的历史可查询，`linkAvailable=false`，不能回看或使用旧链接，也不占活动名额。恢复不修改源实例或原备份。提交后重新加载密钥并复验，截断 checkpoint、关闭数据库后才标记准备完成。密钥持久化后若失败，保留现场，不能在同一目标上重试。[分享测试](tests/SqliteShare_unittest.cc)还验证准备后更换分享密钥会阻止[封存与发布](../../storage/local/CONTRACTS.md#备份与恢复发布)。

[注销恢复测试](tests/SqliteAccountDeletion_unittest.cc) 使用规范化副本和已核验清单检查三个处理中阶段及已完成状态。恢复的任务从副本中的阶段继续，不修改源实例。

## 审计与完成运行保留

[SqliteAuditRetention](SqliteAuditRetention.h) 对身份、目录、Drive、传输、维护、Browse、账户注销、传输策略、用户数上限和分享十类审计表共用一个总删除预算。注销任务按原用户 ID 保存，过期审计清理后仍可查询。每张表先按过期索引取得有界候选，再按表轮转删除，避免一个长期积压的表阻塞其他表。轮转位置只在确认提交后推进，失败不会声称已删除。

完成的维护运行按 90 天规则清理；仍有未验证动作、隔离、异常对象或上传责任的运行，不会仅因年龄到期被删除。保留清理不替代修复确认，也不能用来绕过启动阻断。

[维护专项测试](tests/SqliteMaintenance_unittest.cc)覆盖真实数据库、副本、取消、失败事务、未知提交和文件故障。[内容专项](tests/SqliteContent_unittest.cc)覆盖两种内容模式下的用户上限读写与错钥拒绝、尾槽证据、认证失败和独立目录恢复。
