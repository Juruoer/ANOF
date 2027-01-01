# 调度、恢复与服务生命周期

runtime 的主要工作是安排业务在哪个线程执行，以及在请求结束后把资源收好。HTTP 回调在所属事件循环上运行；数据库、密码和文件操作交给各自的工作线程。本文中的 owner loop 指拥有执行器的事件循环，“完成处理”包含结果回调返回和相关资源释放，而不只是 worker 算出了结果。

## 从请求到完成回调

以创建目录为例：HTTP 层构造类型化命令，提交给 [MetadataExecutor](MetadataExecutor.h)。执行器在接纳时预留任务和完成存储，元数据线程调用应用用例并提交事务，再通过 [CompletionPump](CompletionPump.h) 通知事件循环。事件循环消费结果、调用 HTTP 层提供的回调，然后归还任务名额。

```mermaid
sequenceDiagram
    participant H as HTTP / owner loop
    participant M as MetadataExecutor worker
    participant P as CompletionPump
    H->>M: 接纳命令，预留名额
    M->>M: 执行用例和短事务
    M->>P: 保存结果并通知
    P->>H: 延后调用完成回调
    H->>H: 回调返回，释放名额
```

同步拒绝不会再回调；接纳后会在所属 loop 延后完成一次，包括取消的任务。回调应短小，不阻塞 loop，也不能在回调内销毁执行器。HTTP 状态通过弱引用访问，以免请求已经结束而任务仍持有它。

[TaskDispatcher](../application/ports/TaskDispatcher.h) 是接入层看到的接口，不包含 muduox 或数据库类型。内部 `submitOperation` 供 runtime 组合阶段使用，不开放为 HTTP 任意提交闭包的入口。

## 元数据线程与容量

`MetadataExecutor` 在 owner loop 构造，`start(factory, started, stopped)` 只接受一次启动。工厂在 worker 上创建 Store、Clock、ID 生成器及所需身份资源，资源也在同一个线程销毁。不要在 loop 上打开数据库，再通过闭包把连接转交给 worker。

空工厂、重复启动或线程创建失败同步返回错误。启动接纳后，资源缺失或工厂异常通过异步启动结果报告，并完成停止清理。`started` 成功只说明元数据资源可用，整个 HTTP 服务还没有就绪。

设 `maxPending=Q`，默认 Q 为 256；`drainBatch` 默认 32，范围为 1～32。待执行队列最多 Q 项，所有尚未释放的任务合计最多 Q+1 项。后一个计数包括排队、运行、等待回调以及正在回调中的任务，因此取消请求或清空待执行队列都不能提前归还名额。回调重入提交也受此限制。

两个环形队列在构造时分配，完成队列有 Q+1 个位置。完成发布移动已有任务与结果，不再扩容业务存储。执行器限制任务数量，调用者仍须控制输入和闭包大小。

未就绪或已停止的提交返回 `Stopping`；队列满返回 `QueueFull`。空回调、序号耗尽或接纳前分配失败返回 `InternalError`。任务 ID 只是执行器内部关联号，与请求 ID、节点 ID 不同，不能拿它作为幂等键。

### 取消与异常

`TaskHandle` 可以移动，也可以比执行器活得更久；销毁句柄不会取消任务。`cancelBeforeStart()` 可跨线程调用，与 Queued → Running 原子竞争：

| 结果 | 调用者应如何理解 |
| --- | --- |
| `Cancelled` | 不再执行该排队任务，但条目和完成回调仍需处理 |
| `AlreadyRunning` | 工作已开始，事务照常完成，不能据此判断回滚 |
| `AlreadyTerminal` | 已有终态，不表示完成回调一定已经消费 |

应用正常返回的错误保持原分类。无法确定写入效果的执行异常映射为 `CommitOutcomeUnknown`，保留创建目录的 attempt 信息，不自动重试。任务和外部回调异常分别计数，回调异常也不会触发第二次完成。可通过 `snapshot()` 查看队列和异常计数。

## 完成通知为何需要定时器

CompletionPump 合并多次通知，通常只保留一个待执行的 `queueInLoop` 回调，每轮消费至多配置的批量，剩余结果留到下一轮。消费结束检查与通知标志使用同一同步边界，避免刚检查到空队列就丢失新通知。

`queueInLoop` 的分配可能失败，已经接纳的结果不能因此丢弃。Pump 在构造时注册 10 ms 恢复定时器，投递失败时由定时器继续消费。启动、停止和线程退出使用固定控制状态，不占业务槽位。`postFailures()` 记录投递异常。

定时器也检查线程退出 future。worker 先销毁资源，真正退出后 future 才就绪；loop 看到就绪再 join，不等待仍在运行的线程。线程退出通知的登记若分配失败，会在执行资源工厂前拒绝启动。10 ms 是轮询周期，不是实时保证；loop 自身被阻塞时无法按时执行。

测试注入的 Post 必须线程安全、延后执行，且抛异常表示未接纳回调。不能改为可能内联执行的 `runInLoop`。Pump 内部 drain/idle 不得抛异常，外部业务回调由执行器隔离。

## 启动一个实例

[InstanceServer](InstanceServer.h) 在基础调度库之上装配 HTTP、密码、SQLite 和文件资源，持有 `PreparedInstance` 中的实例锁。基础 [AnofRuntime](AnofRuntime.h) 只协调元数据与外部 HTTP 的生命周期，不自行创建服务器、锁或配置。

启动顺序如下：

1. [prepareContentInstance](InstanceInitialization.cc) 取得排他锁并读取配置。`protectInstance` 核对实例内容绑定，加密实例还要加载外部密钥。维护检查通过后，租约和内容保护对象随准备结果交给服务。
2. InstanceServer 创建元数据、密码和磁盘资源，完成上传恢复、已有 DELETING 对象的处理和最终对账。
3. 使用 muduox `DeferredListen` 构造服务器，在 owner loop 调用 `tryStart()`。
4. 监听成功后报告 ready 和实际端口。端口配置为 0 时返回系统分配的端口。

配置允许 `127.0.0.1` 或 `::1` 回环监听。开发 HTTP 模式不允许 Cookie 会话、Origin 或可信代理配置；HTTPS 代理模式要求规范的 Origin 和可信回环代理。队列最多 256、HTTP 在途请求最多 128，HTTP 停止宽限为 0～30 秒。配置由 InstanceServer 传给 HttpApi，Cookie/Bearer 共用 worker 和停止流程。

构造 InstanceServer 不绑定端口。接纳启动后只通知一次 ready；初始化期间停止以 `Retryable` 报告取消。ready 回调抛异常会请求停止，停止回调异常计入 `notificationExceptions()`。对象不能重启。

监听错误中，地址占用映射为 `Conflict`，权限不足为 `Forbidden`，临时资源不足或系统调用中断为 `Retryable`，其余为 `InternalError`。服务不自动改端口或重试；监听失败也要等待 worker 和完成回调清理，再报告 Stopped。

## 停止顺序和锁的寿命

停止先关闭业务与维护准入，再请求 HTTP 停止。在 HTTP 宽限期内，保留上传协调器供既有请求继续 feed/finish；HTTP 清理结束后，取消剩余传输并等待文件操作和句柄关闭。没有启动 HTTP 的失败路径直接进入清理。

维护、上传和下载的阶段全部结束后才能停止磁盘；身份任务与密码线程也需退出。之后停止元数据，等全部 worker 退出和完成回调消费完，再结束 loop。InstanceServer 在自身回调栈之外析构，实例锁最后释放。仅观察到 `Stopped` 状态还不意味着实例锁已经释放。

MetadataExecutor 停止时将尚未运行的任务标为取消，正在运行的工作正常结束。它在完成名额归还、线程退出 future 就绪且 Pump 没有待执行通知后 join。析构不会替调用者阻塞等待或 detach；没有先停止便销毁活跃执行器会触发 fail-fast。

使用基础 AnofRuntime 时，调用者还需在实际 HTTP 启动后调用 `markHttpStarted()`，在真实停止回调中调用 `markHttpStopped()`。这两个方法只接收通知，不独立核实服务器状态。HTTP 和元数据先后结束均可，两个条件都满足才报告最终停止。

## 身份与密码任务

[InstanceServer](InstanceServer.cc) 从启动配置取得登录策略，交给 [IdentityExecutor](IdentityExecutor.cc)。列出和撤销会话共用身份任务名额，只需访问元数据线程，不占密码线程。退出其他登录不会中断已获准的读取，新请求仍须重新鉴权。

服务器能力查询直接读取[装配时生成的快照](InstanceServer.h)。Cookie 登录取决于 webEnabled，查询无须投递元数据任务，也不能据此判断请求方的登录状态。

[AdminResourceExecutor](AdminResourceExecutor.h) 通过元数据队列校验管理员会话。注册默认额度从数据库读取，替换时带版本条件。完整概况由 [UploadExecutor](UploadExecutor.h) 分阶段读取元数据、磁盘状态和所属循环的传输名额。三处有各自的采样时间。轻量刷新在授权后只取循环上的计数，不排队等待磁盘。

[InstanceIdentity](InstanceIdentity.cc) 在元数据线程读取实例 ID 与密钥标识，关闭读快照后通过实例锁分别加载邀请和分享密钥。绑定不符时启动失败。密钥由工作线程持有，先于服务器释放实例锁销毁。只传数据库路径的离线工厂无法签发或回看邀请。

[IdentityExecutor](IdentityExecutor.h) 借用已经就绪的 MetadataExecutor。登录和改密先读取资料、关闭快照，再交给单独的密码线程计算，最后回到元数据线程复核并提交。注册先计算哈希，再提交邀请消费和账户创建。不存在的账户也执行 dummy 验证。

最多 8 个密码工作流、128 个身份任务，计数一直保留到完成回调释放；构造选项只能收紧这些限制。密码线程一次使用一个 64 MiB 工作区。取消可以阻止进入最终事务，但不会强行终止正在计算的哈希或已经开始的事务。旧密码验证失败不计算新哈希，秘密输入用完后销毁。

[AuthenticationLimiter](AuthenticationLimiter.h) 使用单调时间维护令牌桶：

| 范围 | 突发量 | 持续速率 |
| --- | --- | --- |
| 全局 | 16 | 每分钟 30 次 |
| 来源地址 | 5 | 每分钟 10 次 |
| 来源与规范登录名 | 3 | 每分钟 5 次 |

来源由可信入口提供，IPv4 统一为 mapped IPv6。最多保存 1024 条来源及组合记录，闲置 10 分钟后回收，满表拒绝新条目。登录/注册在接纳前限流；改密先鉴权并取得真实登录名，再在 owner loop 限流，因此可能以已接纳任务的完成结果返回 `RateLimited`。HTTP 中速率拒绝为 429，队列满为 503，会话数量达到上限为 409。

登录与注册最终阶段前，按需至多每分钟清理一次失效会话，每次最多 200 条；没有空闲周期清理，改密也不触发该清理。业务事务与会话规则见[身份用例](../application/identity/README.md)。

### 登录失败采样

密码错误返回给请求方时，不等待审计写入。[IdentityExecutor](IdentityExecutor.cc) 在所属循环上用[单调时钟窗口](internal/FailedLoginWindow.h)限制额外任务。同一账户和来源地址 60 秒内最多接纳一次，整个进程每秒最多 8 次，最多保留 4096 个组合和 32 个未完成任务。只有成功入队才占用窗口。进程重启后窗口清空，已提交的记录仍在数据库中。

采样任务只带账户标识、版本和登录事实等复核材料，不保留密码或令牌。即使登录请求已经结束，停机也要等已接纳任务的完成通知归还名额。写入结果未知时，下一项任务先换连接，不重放该样本。

### 事件与存储查询

[InstanceServer](InstanceServer.h) 的 `activityDispatcher()` 由 [AdminResourceExecutor](AdminResourceExecutor.cc) 实现。本人查询也走这个执行器，权限由[应用服务](../application/identity/ActivityService.cc)在元数据快照中判断。事件分页和存储汇总都通过元数据队列执行。排队期间取消会收到 `CancelledBeforeStart`，已经开始的查询仍要等工作线程交回结果。HTTP 连接断开不能当作查询已经释放快照。

## 文件线程与传输

[DiskExecutor](DiskExecutor.h) 固定使用两个线程，各自创建和销毁文件 Store。任务绑定通道，文件句柄和哈希状态不能换线程。默认普通待执行队列为 256、清理队列为 8，加上两项运行任务，最多保留 266 项未消费工作。普通任务不能占清理预留槽。接纳的文件任务仍要执行并交付结果，停止后也不跳过清理。

[UploadExecutor](UploadExecutor.h) 在所属事件循环安排元数据和磁盘工作。控制命令最多 128 项。PATCH 占上传名额，附件和预览 GET 共用下载名额。实例默认允许 5 条上传和 8 条下载，同一账户跨会话默认允许 2 条上传和 4 条下载。两个方向独立计数。单条流最多有一个在途操作，取消后要等文件清理结束才归还名额。

[TransferRateBucket](TransferRateBucket.h) 在每个方向同时检查实例和账户的字节额度。有限速的桶从零开始，最多积累一秒的额度且不超过 64 KiB。共享实例额度时先在可运行的账户间轮转，再在同账户内轮转。获得额度后，调用方在同一轮按实际接受的字节结算。额度不足时注册一次唤醒，取消会撤销等待。在线策略写入使用同一 metadata 队列，完成回调依次回到 owner loop，先更新活动流再通知请求方。调低并发数只影响对应方向的新请求。

### PATCH 的确认点

PATCH 的 `feed` 接纳后移交缓冲，拒绝时仍归调用者；前一个 feed 完成后才可继续，`finish` 只接受已收齐声明长度的流。除等待本地字节额度外，120 秒没有实际进展会取消生产，但仍等待已运行任务结束。

传输缓冲最多 64 KiB，加密存储每块 32 KiB。一次 PATCH 可以从半块开始，也可以在半块结束。假如数据库指向尾槽 A，续写后仍不足一块，先将新尾块写入 B 并同步。此时崩溃，恢复仍以 A 为准。只有确认事务将块版本、偏移和有效槽一起提交后，B 才成为恢复依据。

[UploadExecutor](UploadExecutor.cc) 收到成功回执后，安排原通道用原句柄调用 `finishPatch`，清理旧槽并同步目录。清理失败会冻结该上传，已提交的偏移仍然有效。提交结果未知时先重开存储确认检查点，不能直接删除任一尾槽。详见[内容端口契约](../application/ports/CONTRACTS.md#内容保护与分块写入)。

### 校验和巡检

哈希校验同时最多一条，逐块读取，其余 VERIFYING 记录等待扫描调度。通道 0 处理 PATCH 和文件维护，通道 1 处理哈希。发布结果未知则结合持久意图、文件位置、长度和摘要判断，无法确认的上传冻结到重启恢复。

每 60 秒分别扫描一页活动上传和待清理上传，默认每页 64 条。两条游标独立推进，到末尾后从头重访。两页共用有界投递窗口。到期历史单独清理，默认每批 100 条。账户禁用在事务中写取消标志和新的 generation，提交后通知促使协调器读取它；重新启用账户不会复活上传。

### 下载的读取资格

下载先取得元数据授权，再通过 [BlobAccessRegistry](BlobAccessRegistry.h) 取得共享读资格，重新检查权限和内容关联，最后打开文件核对类型与长度。HEAD 不占正文名额，但仍受控制命令和磁盘队列限制。

预览时，[UploadExecutor](UploadExecutor.cc) 在文件所属的磁盘线程上向[类型识别器](../domain/transfer/README.md#如何识别预览类型)提供按原文偏移定位的读取接口。每次请求都从首块开始探测，需要时复用缓冲区读取其他块。探测和后续 Range 使用同一句柄。探测样本不会作为第一段正文发送，也不向网络限速器扣费。HEAD 和不支持的预览都先关闭文件，再交付无流结果。可读取的 GET 交付流，由 HTTP 层根据条件和范围决定是否读取正文。

下载范围按原文定位。即使只读取加密块中的一个字节，文件线程也要取得对应版本并认证整块，再交付请求范围内的数据。认证失败时不得交付该块，响应已开始时的处理见[内容加密与传输](../transport/http/STREAMS.md#内容加密与传输)。存储布局见[内容格式与随机读取](../infrastructure/storage/local/CONTRACTS.md#内容格式与随机读取)。

每次 `pull` 最多返回一个 64 KiB 块。HTTP writer 接纳多少字节，就通过 `consumed` 确认多少；上一块没有全部确认前不能继续 pull。零字节不刷新无进展期限。`blobPinned()` 只供观察，内容删除仍要取得注册表的排他资格。

取消回调在 owner loop 调用；注册时若流已经取消，可以同步调用，因此回调必须幂等并弱引用请求状态。请求结束或流析构只发起停止，读资格要保持到文件在所属通道关闭并消费完成结果。已授权下载不随登出结束，但确认禁用账户或受理注销后，协调器会取消该用户的活动读流。提交结果未知时先重新核对账户状态。

### 分享访问与下载

[ShareExecutor](ShareExecutor.h) 将创建、回看、兑换、目录读取和保存副本交给身份执行器。兑换使用独立的 [VisitLimiter](VisitLimiter.h)，按全局、来源及来源与分享的组合限制尝试次数。只有成功签发短期凭据才尝试记录访问，密码挑战不计数。

[IdentityExecutor](IdentityExecutor.cc) 为一次[保存](../application/sharing/README.md#保存到个人空间)保留一个身份任务名额。预检和每一项写入分别提交给元数据线程，完成后回到所属事件循环，再安排下一项。这样其他任务能在两项之间执行，也不必跨队列等待持有事务。预检和逐项执行共用 5 秒单调时钟预算。停止信号或预算到期会阻止下一项启动，不能撤销已经提交的副本。保存不读取文件正文，不占下载名额。

匿名访客跨链接共用一组名额和带宽，已登录访客与自己的普通下载共用账户限制。两者都计入实例总量，实例名额和访客名额同时耗尽时优先报告实例满。只有分享附件首次被 writer 接纳非空正文时才尝试记录下载，预览不触发这条通知。

撤销链接或移出分享范围后，已经获准的读取可以继续。每个新 Range 都重新授权并独立申请下载名额。播放器拖动时，新旧请求可能重叠，旧请求尚未退出时会继续占用名额。两次读取之间没有活动流就不保留名额。停止时先拒绝新的分享读取，再按普通下载流程清理已接纳的传输。

[MaintenanceExecutor](MaintenanceExecutor.cc) 在启动和每 60 秒的巡检中尝试清理失效历史。分享清理不依赖磁盘 GC，元数据队列满时留到下一轮。

成功兑换后尝试记录一次访问。下载计数要等 HTTP 首次写入非空文件正文，每个新的 Range 请求都有可能单独计数。元数据繁忙、已有计数在途或正在停机时可以丢弃通知，不重试，也不占用清理名额。这两个数都不能证明对端收到了完整文件。

## 启动恢复与后台清理

上传恢复先核对账本，再枚举内容目录检查归属和已发布对象的类型、长度，最后处理上传记录：

| 状态 | 恢复行为 |
| --- | --- |
| CREATING | 补齐安全的空暂存文件 |
| OPEN | 按持久检查点保留已确认前缀和有效尾槽，清理未确认部分。缺少已确认数据时拒绝启动 |
| VERIFYING | 重新排队校验 |
| READY | 核对摘要，保留目标，等待明确完成请求 |
| COMMITTING | 核对源/目标位置与完整摘要，继续发布并补目录同步 |
| 终态且待清理 | 删除文件、同步目录，再确认释放预留 |

未知文件保留原样并阻止启动。AVAILABLE 对象缺失属于完整性错误；DELETING 可以已经缺失，由删除恢复补同步和结算。登记的 UNAVAILABLE 对象要求损坏证据未变化，隔离文件必须对应 HELD 记录并与账本一致。未完成离线维护也会阻止在线启动。启动检查不重新哈希所有正常内容，完整摘要检查由 Full FSCK 完成。

[MaintenanceExecutor](MaintenanceExecutor.h) 复用元数据和磁盘线程，每 60 秒最多处理 16 条到期回收站、16 条 DELETING 重试和 16 个新清理候选。只运行一条内容删除链，各阶段让出 loop；队列满则延后，不积累 tick。

删除取得排他资格后，先标记 DELETING，再 `removeAndSync`，最后用新事务删除记录并释放物理计费。文件已经不存在也要同步父目录。未知提交通过新连接确认；无法判断时保留对该内容的封锁并暂停维护，重启后恢复。新到期条目和新清理候选不必在监听前全部清完。

[DriveExecutor](DriveExecutor.h) 同样复用元数据队列和线程，默认最多 128 项任务直到完成回调结束。它处理移动、复制、移入回收站和永久删除等写请求，执行中发生异常时返回 `CommitOutcomeUnknown`；不增加独立线程或等待队列。

文件批次也占用一个 DriveExecutor 名额，直到最后的回调返回。它在首次写入前读取会话，然后每次只把一个目标交给元数据线程。每项沿用单项写事务，重新核对身份、权限和版本。回到事件循环后才调度下一项，其他任务可以在两项之间执行。按原路径恢复使用 BrowseService，其批次与移动、移入回收站、永久删除共用这个入口。

调用方保留命令的 `BatchStopSignal` 副本，在断连或超时时通知执行器。停机和 5 秒单调时钟预算也在项间生效。已经开始的事务自行结束，回执保留已提交项及尚未执行项。提交结果未知时停止后续目标，下一次元数据操作先重新打开连接。

## 离线装配与诊断

[InstanceInitialization](InstanceInitialization.h) 装配初始化所需文件、数据库和密码资源，不创建 HTTP 或 EventLoop。预算、额度和节点账本同事务引导，磁盘余量写入配置。数据库和实例标记共享[格式定义](../domain/instance/InstanceFormat.h)。文件发布完成前保留 pending。`finish` 验证已有引导后完成发布，不重设密码或创建身份。

[InstancePasswordPolicy](InstancePasswordPolicy.h) 统一新建与验证策略：Argon2id v19，65536 KiB、2 次迭代、parallelism=1；验证上限相同。测试使用的小参数不能改变生产装配策略。

[InstanceMaintenance](InstanceMaintenance.h) 在离线调用线程装配 FSCK、备份、恢复和密码重置。[OfflineRecovery](OfflineRecovery.h) 只处理指定上传或 DELETING 动作，复用应用事务，不启动 HTTP、周期维护或无关扫描；事务结束后才做文件工作。

[LogSink](LogSink.h) 使用 1024 个 4096 字节槽位和一个消费者。生产者不阻塞，满队列或竞争超限时丢弃诊断并计数；停止时先停止生产者，最多等待两秒刷出，再报告丢弃并等待线程退出。借用的输出 fd 必须活得更久，销毁时恢复其原标志。普通文件底层 I/O 卡住不受管道的非阻塞保证保护。

服务日志使用静态路由模板和固定分类，不记录原始 URL、头、正文或异常文本。muduox 自由文本替换为脱敏事件；日志失败只输出固定计数，避免递归记录。

[AuditRetentionExecutor](AuditRetentionExecutor.h) 每 60 秒提交一项元数据任务，按原始 UTC 和保留期清理审计，各表共用批次预算。另用短事务清理达到 90 天、且无文件责任的已完成维护记录。队列满延后，提交未知暂停；停止仍等待任务完成后才关闭元数据。

## 阅读测试与排查问题

- [Runtime_unittest.cc](tests/Runtime_unittest.cc)：队列、回调重入、取消竞争、投递失败和线程退出。
- [InstanceServer_unittest.cc](../../tests/integration/InstanceServer_unittest.cc)、[ServeProcess_unittest.cc](../../tests/integration/ServeProcess_unittest.cc)：真实服务启动、端口冲突、信号停止与锁释放。
- [IdentityExecutor_unittest.cc](../../tests/integration/IdentityExecutor_unittest.cc)：密码计算期间的并发修改、限流和取消。
- [UploadExecutor_unittest.cc](../../tests/integration/UploadExecutor_unittest.cc)、[DownloadExecutor_unittest.cc](../../tests/integration/DownloadExecutor_unittest.cc)：实际小文件传输、持久状态恢复与资格释放。
- [HttpDownload_unittest.cc](../../tests/integration/HttpDownload_unittest.cc)、[Maintenance_unittest.cc](../../tests/integration/Maintenance_unittest.cc)：HTTP 写背压、账户禁用及内容读删互斥。

这些测试区分组件替身、真实实例和子进程故障。实际 write WouldBlock 有覆盖，start/finish WouldBlock 和生产期限的自然超时并未由此建立。运行入口见[测试说明](../../tests/README.md)，关停及时间问题可启用[诊断工具](../../tests/diagnostics/README.md)。

## 浏览查询与游标签名

[BrowseExecutor](BrowseExecutor.h) 复用 MetadataExecutor 的队列和完成存储，最多保留 128 个未退休任务，不另建线程。读任务异常返回 InternalError；上传记录删除和原路径恢复等写任务异常按 CommitOutcomeUnknown 处理。取消只能与任务开始竞争，运行中的事务仍须完成；回调抛出也会归还名额。

[HistoryDeletionExecutor](HistoryDeletionExecutor.h) 通过浏览队列删除上传记录，通过身份队列删除邀请，不单独分配线程或队列。InstanceServer 通过 `browseDispatcher()` 暴露该入口，并在停止时关闭其准入。metadata worker 退出并处理完完成回调后，才满足实例停止屏障。`cursorAuthenticator()` 返回本实例独有的签名器，密钥不持久化，生命周期覆盖 HTTP 对象及其回调清理。签名器构造失败使实例创建失败。

## 账户注销与传输恢复

`InstanceServer::accountDeletionDispatcher()` 借用实例持有的身份执行器。密码 worker 验证操作者的当前密码，元数据 worker 重新鉴权并提交。提交结果未知时，下一项元数据工作先重开连接，后台通过未完成任务和未清传输责任恢复进度。

同一个身份执行器通过 `managementBatchDispatcher()` 提供管理员注销列表及三种账户批量操作。列表在一个读快照内验证会话、游标绑定和当前页。批量注销先读取操作者快照，在密码 worker 验证一次；每个目标的事务再检查会话、密码版本和目标条件。禁用和撤邀沿用各自单项写事务。

一个批次只占一个身份任务槽。每个元数据任务处理一个目标，再回到 owner loop 通知已禁用或已受理的用户，并决定是否调度下一项。预算和停止信号在目标之间生效；提交结果未知时保留该项的未知回执，停止后续目标，下一次元数据操作必须先重开连接。

上传执行器完成启动扫描后，按用户 ID 轮流处理注销。每次只占一个上传租约或推进一个数据库批次。已有读流收到取消通知，写入中的文件等其 worker 归还租约后再处理。恢复 COMMITTING 上传时先定位暂存文件或候选对象，核对已移动对象后才能确认清理、释放物理预留。清理遇到存储故障会延后重试；完整性受阻的任务在下次启动复核。停止时，正在处理的批次计入同一个排空屏障。
