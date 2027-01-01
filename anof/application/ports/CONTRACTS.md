# 仓储、调度与维护端口契约

这些接口约定应用如何使用数据库、文件和调度资源。实现一个新适配器时，不仅要匹配方法签名，还需要保留事务、对象寿命与失败结果的含义。模块导航见 [README](README.md)。

一次普通写操作先打开事务，通过它取得授权与仓储视图，完成业务和审计后提交。仓储不能自行提交；事务结束后，借用的仓储引用也失效。密码和文件操作必须在事务之外执行，随后用新事务复核条件。

## 快照、事务和仓储

[MetadataStore.h](MetadataStore.h) 分别开启只读 `MetadataReadSnapshot` 和可写 `MetadataTransaction`。同一 store 同时只能存在一个快照或事务；对象及其仓储在 metadata worker 使用，不跨线程。返回值自有，仓储引用只在其所属快照或事务存活期间有效。store 必须最后销毁。读快照只暴露 Reader；写事务提供 Repository 与两类审计，共享一个事务，仓储不能自行提交。写事务未提交析构回滚；提交结果未知不能视为回滚，也不能自动重试。

- `AuthorizationReader` 根据摘要、凭据模式、期限、撤销状态、用户启用状态和 epoch 检查 Session。业务必须在同一快照检查可见性；写用例在修改与提交前复验。
- `UserReader::list` 返回按规范 UserId 升序的有界资料页，仅列在册用户，包括管理员与禁用账户，严格晚于给定位置；不读取密码快照，不携带授权或跨页快照。授权由应用在所属快照或事务中完成。
- `UserRepository` 的登录名冲突为 `LoginConflict`。条件写失败为 `PreconditionFailed`。替换密码要求用户启用且密码版本、epoch、用户 revision 均匹配，然后递增三者。禁用管理员被拒绝；禁用实际发生时递增 epoch/revision，再启用只增 revision。撤销 Session 和审计由应用在同事务完成；人数检查与插入也必须在同一写事务。
- `SessionRepository` 的活跃计数不含到期、撤销或 epoch 失效项。应用在插入事务内检查 Cookie 和 Bearer 的合计数量，达到配置上限时返回 `SessionLimitReached`。清理按 expires_at/digest 排序、每批最多 200 项。撤销返回实际变更标志，避免重复审计。
- 同一快照的 `sessions()` 还需提供 [SessionManagementReader](SessionManagementRepository.h)，写事务则提供 `SessionManagementRepository`。仓储核对调用者凭据和账户的绑定。列表按创建时间降序、会话 ID 升序返回，必须恰有一项为当前登录。传给应用的列表不含令牌摘要。
- `InviteRepository` 的消费必须原子递增次数；未知、到期、撤销、耗尽统一为 `InviteUnavailable` ，注册其余步骤失败时一并回滚。列表不包含摘要或明文；撤销不存在项为 `NotFound`，已撤销项返回 false。
- `SpaceReader::findPrivate` 按用户查私有空间，无匹配返回空值，不执行授权；应用确认用户存在后将必需空间缺失视为 `IntegrityError`。`listAccessible` 返回本人私有空间和公共空间，按 SpaceId 排序；必需空间缺失为 `IntegrityError`。 `NodeReader` 查询前需检查父路径及可见性，children 按 UTF-8 名称字节及 NodeId 排序。`Page` 至多返回请求条数，next 表示仍有后续项，不代表跨页快照。
- `QuotaRepository` 以 expected revision 修改额度；下调不得低于 used+reserved，否则 `QuotaExceeded`。实际额度或占用变更递增 revision，溢出整体失败。根插入、空间、初始额度由同一事务完成；根初始 revision 为 1。
- `SettingsRepository::insertBootstrap` 仅用于首次引导。目录审计和身份审计分开访问，身份事件使用封闭 variant，不接受任意 action/JSON，不包含密码、token 或摘要。

### 事件分页和存储明细

[ActivityDispatcher](ActivityDispatcher.h) 接收已解码的请求和游标。[ActivityReader](ActivityRepository.h) 借用鉴权所用的读快照。一次查询的所有来源共用一份工作量预算，耗尽时返回 `QueryLimitExceeded`，不能返回不完整的页或合计值。存储统计直接使用快照内的账目，不扫描磁盘。

事件按时间降序、来源编号升序、来源内序号降序排列。续页严格从给定位置之后读取，即使清理已删除定位行，也能沿用排序值。一次请求可能产生多条事件，不能按请求 ID 去重。各来源可展示的字段见[查询范围与分页](../../infrastructure/persistence/sqlite/ACTIVITY.md#查询范围与分页)。

[FailedLoginSink](ActivityRepository.h) 只负责尝试接纳失败样本。写任务从同一事务的 `identityAudit()` 取得 `FailedLoginRepository`，原账户不再符合条件时 `appendIfCurrent` 返回 false。提交结果未知时不重放。

### 默认配额与实例限制

[AdminResourceDispatcher](AdminResourceDispatcher.h) 读取和替换注册默认配额。[OverviewDispatcher](OverviewDispatcher.h) 提供管理员概况与轻量刷新。概况中的[传输限制](../../domain/transfer/InstanceTransferLimits.h)来自启动配置，账户实际额度单独查询。磁盘采样前结束元数据事务，轻量刷新只在鉴权后读取所属循环的名额计数。

[SettingsRepository](InstanceSettingsRepository.h) 的 `replaceQuotaDefaults` 只接受两组完整额度。设置版本与用户数上限共用，所以即使额度数值相同，也要先匹配实例和版本。返回的 `current` 是事务中的值。仅当 `changed` 为真时，调用方在同一事务追加 `QuotaDefaultsChanged`。现有成员的额度由 `QuotaRepository` 单独管理。

[NodeReader](NodeRepository.h) 的 `activeNameExists` 要求调用方已在同一快照检查空间权限和父路径。它按名称字节精确查找同一目录的活动文件和目录。回收站条目和未发布上传不占名。查询错误不能按空闲处理，查到空闲也不会锁定名称。

## 注销任务

[AccountDeletionStore](AccountDeletionStore.h) 在同一事务中提供会话、账户、上传与注销任务仓储。受理时冻结活动上传、撤销会话、使分享失效、创建唯一任务并写入审计。普通资料查询从此查不到目标；管理员按旧用户 ID 读取任务快照。同一登录名只在最终清理事务提交后释放。

后台按任务版本分批提交。每次文件操作前先结束数据库事务，操作后再确认文件责任和预留。提交结果未知时，调用方须重开连接，用任务和剩余资源核实进度。[AccountDeletionDispatcher](AccountDeletionDispatcher.h) 对外提供受理和查询，HTTP 超时后已提交的任务仍会继续。

[DeletionListingStore](DeletionListingStore.h) 提供注销列表专用读快照。应用在快照内验证管理员身份，核对游标中的实例、操作者、状态筛选和页大小，再读取任务。仓储返回条目及末项位置，查询预算耗尽时返回错误。翻下一页会打开新的快照。

## 传输策略与目录复制

[TransferPolicyDispatcher.h](TransferPolicyDispatcher.h) 定义两个入口。`TransferPolicyDispatcher` 处理上传并发和双向速率，`TransferCapacityDispatcher` 处理下载并发与本人上传容量查询。容量查询在同一快照中读取本人的活动数和总记录数，不占用名额。

[TransferPolicyRepository](TransferPolicyRepository.h) 保存在线默认速率和账户覆盖。上传、下载并发各自维护版本。更新时在同一事务核对目标和版本、写入变化及审计。同值写入也要检查版本，通过后不递增版本。

每条正文流通过 [TransferByteAllowance](TransferByteAllowance.h) 在所属的事件循环领取额度。返回零时等待一次唤醒；取得额度后按实际接收的字节结算，取消时归还未用额度。

[DirectoryCopyRepository](DirectoryCopyRepository.h) 借用当前目录写事务。应用负责额度、全局节点账本和提交前的身份复核。仓储核对完整的有界子树及新旧 ID 映射，创建节点和内容引用，更新一次目标父目录版本并记录一次目录复制审计。任一步失败都不能提交部分子树。

## 批量命令

[BatchDispatcher.h](BatchDispatcher.h) 定义两个入口。管理端口接收注销列表查询以及批量注销、禁用和撤邀；文件端口接收移动、移入回收站、恢复和永久删除。写命令持有 1～100 个按输入顺序排列的目标，规范化后的 ID 必须互异。批量撤邀只需邀请 ID，文件和账户变更每项携带自己的版本条件。[命令与结果类型](../batch/BatchCommands.h)

一次接纳对应一个完成回调，每个目标各自提交事务。收到逐项回执时，调用方按原位置及 ID 对应目标：成功项给出该操作的结果，拒绝项给出已确认无写入的原因。提交结果未知时，该项可能已生效，余项标为未执行。断连或超时时，调用方通过命令共享的 `BatchStopSignal` 通知执行器；正在执行的事务仍可能提交。丢失回执后按资源 ID 查询当前状态，注销可按原用户 ID 查询永久任务记录。

## 密码计算与任务提交

[PasswordHasher.h](PasswordHasher.h) 只在独立密码 worker 执行，调用前释放数据库快照/事务。`EncodedPasswordHash` 的结构校验要求调用者提供明确的参数预算；它不执行密码验证。`CredentialIssuer` 返回只移动的秘密明文及独立摘要，随机生成在 worker 或离线初始化执行。邀请摘要与 Session 摘要是不同类型。失败或不确定提交不得返回新秘密。

[TaskDispatcher.h](TaskDispatcher.h) 定义任务句柄、接纳/拒绝和完成类型。`TaskSubmission` 同步拒绝不回调；接受后恰一次延后完成，由所属 I/O loop 消费。RateLimited 表示速率拒绝（429），区别于 QueueFull/Stopping（503）。取消不强制中断正在执行的事务，销毁句柄不隐式取消。多阶段执行仍只有一个任务身份，不能持事务等待另一 worker。

[InviteHistoryDispatcher](InviteHistoryDispatcher.h) 只接收管理员回看请求。通过快照或事务的 `invites()` 借用 [InviteHistoryReader 或 InviteHistoryRepository](InviteHistoryRepository.h)。回看审计提交成功后才交付原码，列表只能读取邀请元信息。

[HistoryDeletionDispatcher](HistoryDeletionDispatcher.h) 接收上传记录删除及邀请的单项、批量删除。[删除仓储](HistoryDeletion.h) 由事务的 `uploads()` 或 `invites()` 提供。邀请删除与审计同进退，上传删除还要处理两层记录数和登记键。批量请求只有明确提交的项可以报告成功。

[InviteKeyStore](InviteProtection.h) 在持锁期间加载实例密钥。InviteProtection 使用内存中的密钥加解密。调用方须核对实例 ID 和密钥标识，并在加解密前释放数据库事务。

[IdentityDispatcher.h](IdentityDispatcher.h) 提供注册、登录、登出、当前用户、邀请、空间/节点查询及账户管理的类型化重载；实现位于 runtime，应用编排见 [IdentityService](../identity/IdentityService.h)。匿名命令携带 RequestId，鉴权命令使用 [RequestContext](../RequestContext.h)。注册/登录还携带由可信入口核实的 AuthenticationSource，供 runtime 限流。开发 HTTP 使用 socket peer；HTTPS 代理模式由 transport 验证代理及转发信息后构造来源，不能直接相信客户端提供的头。秘密命令和返回值只能移动。游标结构校验在 transport；命令携带的用户/空间/父目录绑定由应用在同一读快照内、授权和可见性检查之后核实。仓储 seek 位置不携带权限；身份 dispatcher 的分页结果由应用加入已核实的 InviteCursor/ChildrenCursor 绑定，供 transport 编码。

[SessionManagementDispatcher](SessionManagementDispatcher.h) 复用身份执行器。单撤命令只携带目标 SessionId，操作者仍由 RequestContext 提供。[ServerInfo](ServerInfo.h) 是启动时生成的公开能力快照，可按值交给 HTTP 入口，不包含账户数据。

`CreateDirectoryDispatcher` 使用同一 TaskSubmission/TaskHandle；其完成结构额外保留 `CreateDirectoryAttempt`，用于提交未知的目录诊断。它不是身份调度的包装。

## 实例初始化

[InstanceInitialization.h](InstanceInitialization.h) 将文件/锁维护与数据库引导分开。`InitializationLease` 持有同一稳定实例锁，析构仅释放资源，不清空半成品；借用的 InstanceLease 不得超过它的寿命。

`create` 只接纳新 .anof，持久化 pending；配置、格式发布和 pending 清理各自报告结果。发布不覆盖已有标记；匹配的已发布标记允许验证 no-op。`createCurrent` 只接受不存在的数据库；`verifyComplete` 只核实当前版本已提交的引导与身份，不补数据或重设密码。维护连接在返回前关闭。

[Initialization.h](../maintenance/Initialization.h) 使用 [InstanceFormat.h](../../domain/instance/InstanceFormat.h) 的实例版本，定义类型化输入及独立 `InitResult`。数据库提交未知与文件发布未知是不同错误。`validateBootstrapSeed` 检查空间/根 ID 不冲突、密码编码未被移动清空及三组根节点额度；不代替文件状态、数据库不变量或持久化校验。维护端口自身不编排用例；[InitializeInstance / FinishInitialization](../maintenance/InitializeInstance.h) 提供对应应用编排。前者额外接收可信入口生成的 RequestId，后者只接收 root，不重新生成身份。

## 端口检查与账户条件

`anof_contract_headers_check` 将 core/domain/application 每个公开头文件独立编译，无具体后端依赖。 `anof_initialization_values_unittest` 检查根额度、引导 ID、秘密所有权及初始化错误分类；`anof_identity_values_unittest` 检查身份文本和秘密格式边界。头文件/值测试不证明具体数据库适配、密码算法或 HTTP 端点正确。

账户命令见 [AccountCommands.h](../identity/AccountCommands.h)。AccountCondition 为用户条件与额度条件的封闭 variant，保留资源绑定；缺失或非法 HTTP 头在 transport 拒绝，合法但目标不匹配由应用返回 PreconditionFailed。改密任务在读取真实身份之后才检查来源/登录名限流，已接纳的任务可通过完成结果返回 `ErrorCode::RateLimited`；与接纳前 `SubmitError::RateLimited` 同属速率拒绝，不混同 Retryable 或 QueueFull。

## 传输能力

[TransferMetadataStore.h](TransferMetadataStore.h) 定义传输能力接口。`TransferMetadataStore` 继承 `MetadataStore`， `TransferTransaction` / `TransferReadSnapshot` 继承已有事务/快照，增加 uploads、blobs、storage 与传输审计。写事务的 `nodes()`、`quotas()` 分别返回支持文件插入、配额预留的派生仓储。这是同一连接与同一事务的能力视图，不能把两个事务拼在一起。基础和传输 begin 方法共享“最多一个活动事务/快照”的限制。接口没有默认空实现；SQLite 已实现传输能力和生产初始化接入，提供类型化 TransferMetadataStore 打开入口。

[UploadRepository.h](UploadRepository.h) 使用自有记录和有界 seek 页。[UploadCapacityRepository](UploadCapacityRepository.h) 在同一写事务按账户和实例检查活动数、记录数及唯一键，按最早可删除时间和 ID 分批清理到期历史；replace 比较 state/generation/offset，并验证不可变字段、单调 generation 和状态不变量。业务授权、独占写资格与配额联动由应用负责；仓储不得自行提交。账户禁用用同一事务的 `markUserCancellation` 标记全部活动上传；重复标记不再递增 generation。自动清除终态历史要求保留期结束且无清理责任。手动删除可提前释放记录名额，文件责任和防重证据由[上传清理](../transfer/README.md#删除后的登记与清理)继续处理。

[StorageRepository.h](StorageRepository.h) 与 [BlobRepository.h](BlobRepository.h) 分离预算和不可变内容；后者没有任意删除接口。逻辑预留的三个操作由 `ReservationQuotaRepository` 提供，实际计量变化递增 quota revision，溢出不能部分提交。物理释放与上传清理标记必须同事务，避免重复扣账。[TransferAuditRepository.h](TransferAuditRepository.h) 只接受封闭事件分类及类型化身份，不记录秘密或文件路径。

[TransferFileStore.h](TransferFileStore.h) 使用类型化 Upload/Blob key 和独占不透明句柄；无 fd 或任意输入路径。磁盘错误区分无空间、暂时故障、完整性和结果未知。单次读写/哈希至多 64 KiB，短写和 EINTR 由适配器处理；提前 EOF 为完整性错误。发布不覆盖且同步目录；删除不存在文件也须同步父目录。目录枚举有界，未知项不转为可操作 key。接口调用本身同步，必须在 disk worker 执行，不能在 loop 或持有事务期间调用。

[TransferDispatcher.h](TransferDispatcher.h) 的 `UploadDispatcher` 提供上传和存储预算操作，`TransferDispatcher` 在此基础上增加下载。命令见 [TransferCommands.h](../transfer/TransferCommands.h)。PATCH 偏移冲突只在授权后返回当前偏移。`feed` 和 `pull` 接纳后移交缓冲区，稍后回调一次。拒绝时缓冲区仍归调用者。`finish` 成功表示数据已同步且元数据已确认。

### 下载和预览的返回值

普通和分享读取都返回 `OpenedDownload`。先核对节点和 `presentation` 是否符合请求目的，再检查 `stream` 和 `allowance`。仅凭流为空无法判断请求失败。

| 读取结果 | 正文流和带宽额度 |
| --- | --- |
| 附件 `Attachment` 或可预览的 `PreviewType` | HEAD 已关闭文件，两者均空。GET 同时交付两者，包括空文件 |
| 不支持预览 `PreviewUnsupported` | HEAD 和 GET 都已完成清理，两者均空。不得改成附件 |
| 授权失败、短读或认证失败 | 返回错误，不交付打开结果 |

通过 `consumed` 报告 writer 实际接纳的字节数，整块消费完才能继续读取。`setCancellationCallback` 用于传播账户禁用、无进展或停机取消。流析构只发起清理，读取资格保留到文件关闭和在途工作结束。

### 初始化与发布

[TransferInitialization.h](../maintenance/TransferInitialization.h) 定义初始化与引导的必填预算包装值。初始化用例/runtime 接纳 TransferInitOptions，数据库 createCurrent 接纳 TransferBootstrapSeed；磁盘余量统一由 InstanceConfiguration.diskSafety 传递。节点账本由 initialNodeAccounting 校验种子并计算根节点数，要求与身份、额度、预算同事务引导。不提供旧实例升级。

`anof_contract_headers_check` 独立编译上述公开头文件。共享真实后端用例见 [TestTransferBackend.h](../../../tests/persistence_contract/TestTransferBackend.h) 与 [TransferContract_unittest.cc](../../../tests/persistence_contract/TransferContract_unittest.cc)：创建回滚、同事务提交、旧 generation 拒绝及清理计量原子性。`anof_transfer_contract_cases` 只编译案例；真实 SQLite 工厂把这些案例接到实际数据库；完整初始化和恢复由独立集成测试验证。

`TransferFileStore::syncPublication` 用于 rename 已成功后的恢复同步：要求源不存在、目标安全，补同步数据与全部相关目录，不改变文件位置；调用方先核实持久化意图和完整摘要。 `syncData` 不能替代目录同步。

### 内容保护与分块写入

[ContentStore.h](ContentStore.h) 将实例保护、元数据和文件读写分开。`protectInstance` 在持锁期间核对实例绑定，返回的对象同时持有租约和内容保护对象。上层通过绑定识别格式，无需取得密钥字节。

- `ContentReader` 在快照中读取检查点和块版本。`ContentRepository` 与上传仓储共用写事务。登记、确认 PATCH、确认封口、移交给 Blob 和最终释放分别调用 `registerContent`、`confirmPatch`、`confirmSeal`、`publishContent` 和 `releaseContent`。
- [ContentTransfer](../transfer/ContentTransfer.h) 向执行器提供 `TransferFileStore` 接口。文件线程通过 `ContentFileFactory` 打开自己的存储适配器，按需从 `ContentIndex` 获取相应范围的版本。文件句柄留在打开它的线程上。

`syncPatch` 只保证候选数据已同步。确认事务还要同时保存块版本、有效尾槽和上传进度。只有明确提交成功，才能用更新后的 generation 构造 `CommittedContentPatch`，在同一次独占操作中由原线程、原追加句柄调用一次 `finishCommittedPatch`。

[ContentPatchCleanup.h](ContentPatchCleanup.h) 要求清理前复核提交回执与文件事实。关闭句柄或析构不会删除旧尾槽。提交结果未知时重开存储核对持久状态，不能拿重开的句柄补用旧回执。清理失败也不能回退已提交的偏移，见 [runtime 的处理](../../runtime/DESIGN.md#patch-的确认点)。

## 文件管理与生命周期端口

[DriveMetadataStore.h](DriveMetadataStore.h) 声明 Drive 读快照/事务，继承传输能力并共用事务生命周期。 [TreeRepository.h](TreeRepository.h) 提供有界树读取、查询和条件整树修改；[TrashRepository.h](TrashRepository.h) 提供条目及可见/过期分页；[NodeAccountingRepository.h](NodeAccountingRepository.h) 提供实例节点名额操作，该写能力由 MetadataTransaction 暴露，使注册、mkdir 和上传与额度/审计共用事务。 增强 Blob/Quota/Storage/Upload 仓储能力通过 DriveTransaction 的协变访问器提供，没有默认降级实现。 这些是纯虚契约；[SQLite 适配](../../infrastructure/persistence/sqlite/SqliteMetadataStore.h) 提供具体 Drive 后端及同连接窄视图。

Blob 内容描述与 BlobRecord 生命周期分开；BlobRepository::insert 必须接收完整记录，不能省略事件时间。 GC 的数据库标记与结算不能代替磁盘同步，调用者仍须持有跨阶段资格。Tree 操作不会自行修改额度或文件；业务负责同事务组合计费、Upload 删除证据与[类型化审计](DriveAuditRepository.h)。 [DriveDispatcher.h](DriveDispatcher.h) 沿用 TaskDispatcher 的接纳、取消和恰一次完成规则，由 [DriveExecutor](../../runtime/DriveExecutor.h) 实现有界调度。 [DriveIdGenerator.h](DriveIdGenerator.h) 只生成 TrashId，不接收用户路径或覆盖已有标识。

GC 标记/结算的应用组合见[MaintenanceService](../drive/MaintenanceService.h)，有界跨 worker 执行见 [MaintenanceExecutor](../../runtime/MaintenanceExecutor.h)。读取和删除由[BlobAccessRegistry](../../runtime/BlobAccessRegistry.h) 统一互斥；取得读资格后仍须 metadata 二次复验。端口返回 DELETING 不代表磁盘已同步或物理计量已经释放。

## 离线检查、修复与备份

[MaintenanceResult.h](MaintenanceResult.h) 区分元数据提交未知和文件发布未知，保留 operation、action、阶段及结果确定性。 [维护应用](../maintenance/README.md)组合这些端口，runtime 提供具体资源，本地运维程序负责命令和计划编码。一次维护操作可能跨越多个方法调用，因此结果同时记录操作 ID、阶段与确定性，不能只凭最后一次调用失败推断之前没有修改。

- [OfflineInstanceAccess.h](OfflineInstanceAccess.h)：既有实例 lease、外部检查副本、目标锁和本运行 staging。检查不打开源数据库；副本及 reader 必须先于 lease 销毁。
- [MetadataInspection.h](MetadataInspection.h)：损坏容忍的分页 finding、对象、隔离和账本事实；损坏行不强制构造正常模型，未完成检查不能证明可修账。
- [ContentMaintenance.h](ContentMaintenance.h) 的 `inspectContent` 按检查点取证，`copyContent` 复制已核对的对象并返回存储摘要。恢复时按页读取索引，以 `ContentIndexValidator` 校验清单。
- [MetadataSnapshot.h](MetadataSnapshot.h)：一致导出、仅副本清理、关闭并验证备份数据库及恢复副本准备；不是 SQL 执行入口。
- [MetadataRepair.h](MetadataRepair.h)：运行/动作证据、异常 Blob、隔离与账本写事务。相关审计同事务；禁止跨文件操作持有事务；提交未知必须关闭后重新取证。动作推进接收完整 MaintenanceActionEvidence，包含实例/计划/run/action/revision 绑定及有界文件事实；文件适配器在事务外重新取证和同步，数据库在事务内核对状态及元数据后置条件，不能只比较摘要。
- [MaintenanceFileStore.h](MaintenanceFileStore.h)：有界文件枚举/观察/复制、隔离、不覆盖发布及备份清单读写；服务器文件键由受检 ID 推导。
- [AuditRetention.h](AuditRetention.h)：各审计表共用批次上限；另有固定90天的已完成执行记录清理，须复验全部动作和不存在文件责任，不能删除仍负责任的记录。
- [MaintenanceIdGenerator.h](MaintenanceIdGenerator.h)：不同用途的随机 ID 返回不同类型。

`InstanceConfiguration` 包含[登录策略](../../domain/identity/SessionSettings.h)、Cookie 会话开关、规范 HTTPS Origin、精确 loopback 代理及受检审计保留/批次值。 开发模式禁止 Cookie 会话、Origin 和代理；正式配置必须配置 Origin 和可信代理。配置检查负责拒绝无效组合，实际请求还由 transport 执行来源与 CSRF 检查。 `CredentialMode` 声明 Bearer/Cookie；Session 活跃计数要求跨模式合计。`CurrentUserView` 是独立公开模型， dispatcher 的 me 返回 `CurrentUserView`，应用在同一鉴权快照读取实例身份。 登录应用接纳两种模式并持久化模式绑定；HTTP 通过统一凭据与同源策略接入两种模式；底层模式支持不能替代入口防护。

`anof_maintenance_headers_check` 独立编译维护公共头；`anof_maintenance_values_unittest` 验证类型边界、证据、配置和计量，不证明真实 SQLite、文件同步、备份恢复或 Cookie 安全性。

### 每次调用的上下文与取消

维护返回对象的所有有取消语义的方法均显式接收 `const MaintenanceContext&`。 [validateMaintenanceCall](OfflineInstanceAccess.h) 统一入口校验：先核对创建时按值保存的 operation ID，不匹配返回 `InvalidArgument`，再检查本次取消并返回 `Cancelled`；失败携带本次传入的 ID 和调用阶段。 入口拒绝的 `NotStarted` 仅表示当前方法未开始，不保证此前操作无效果或事务已回滚。 Reader、RepairSession/Transaction、Inventory、Backup 不得保存 context、取消引用或跨调用的 progress callback；同一操作的后续调用可以使用新的取消标志。缓存 getter 同样校验，只有 `manifest() const noexcept` 纯缓存访问例外。 事务中任一写调用或 commit 失败后不得再提交，须回滚/销毁；析构与回滚不依赖取消上下文。 COMMIT/rename 已开始后的实际成功、错误和未知结果优先于迟到取消，不能改报为无效果。 `anof_maintenance_context_unittest` 检查入口语义及 24 个方法签名；它不替代具体适配器的生命周期和未知结果测试。

### 启动与修复复核

[MaintenanceStateReader](MaintenanceStateReader.h) 提供启动只读快照内的隔离记录查询与未完成维护检测，不暴露 SQL 或离线修复写入口。TransferFileStore 的 stat/inventory 同时返回设备、inode、长度及修改时间证据，用于核对已登记异常。

维护检查 reader 的 repairInvariant 计算计划外数据摘要；InspectionCapture 单独提供配置/格式摘要。修复 session 的 verifyCompletedAction 只读复验已完成动作的元数据后置条件。MaintenanceFileStore.verifyOriginal 验证原始副本的完成标记、源绑定及完整文件集合。MaintenanceRecovery 只恢复单个已持久化意图；MaintenanceDigest 仅计算确定性类型编码摘要。

## 排序浏览与历史证据

[BrowseMetadataStore](BrowseMetadataStore.h) 的快照通过 ListingReader 提供六类展示列表的排序分页。恢复扫描、离线账户枚举和上传名称检查继续使用各仓储的有界枚举接口。Browse 写事务复用目录、额度、树和身份仓储，并提供历史路径与上传记录删除能力。移入回收站必须在该事务中保存完整原路径。恢复不能使用独立提交的目录创建操作拼接。

[BrowseDispatcher](BrowseDispatcher.h) 接收自有命令。应用重新验证已解码游标的身份和查询绑定；[CursorAuthenticator](CursorAuthenticator.h) 只签验有界字节，不解释查询或替代授权。结果与分页截断规则见 [浏览用例](../browse/README.md)。

## 分享授权

[ShareDispatcher.h](ShareDispatcher.h) 中的 `ShareDispatcher` 负责管理命令、分享根查询、目录列表及内容读取。访客读取要出示短期凭据，附带的账户凭据也必须有效，不能把失效登录降级为匿名。

`ShareActionDispatcher` 接收两类命令。兑换结果 `ShareExchange` 可能是密码挑战或正式授权，只有后者可交付令牌。保存命令携带短期访问凭据，调用上下文必须另带接收者的账户会话。调用方保留 `BatchStopSignal`，断开时请求停止。已开始的事务仍可能提交。详见[保存用例](../sharing/README.md#保存到个人空间)。

[TreeReader](TreeRepository.h) 通过 `QueryBudget::activeTreeLimit` 接收本次还能展开的节点数。树过大返回 `TreeLimitExceeded`，查询资源耗尽返回 `QueryLimitExceeded`。不能把截断的结果当作完整目录复制。

[ShareRepository](ShareRepository.h) 在元数据快照或写事务内提供分享及节点范围查询。[ShareProtection](ShareProtection.h) 负责签发、回看和校验凭据，密码计算在事务外完成。授权与签发之间需要重新检查的条件见[分享用例](../sharing/README.md)。[ShareMaintenance](ShareMaintenance.h) 约定维护时的密钥核对和历史转换，恢复不能重新签发旧链接。
