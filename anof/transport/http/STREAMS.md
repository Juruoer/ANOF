# 请求与流的生命周期

HTTP 收到完整请求时，业务工作往往还没结束。接入层把阻塞任务交给 dispatcher，保留发送响应所需的有限状态，然后让事件循环继续处理其他连接。本文沿着接纳、执行、发送和取消说明所有权；请求格式见 [HTTP 协议](WIRE.md)，服务装配见 [README](README.md)。

## 从选择路由到接纳任务

选择器在 HTTP 所属事件循环上同步运行，只做来源、凭据格式、路径、查询和头部检查，不访问数据库、磁盘或密码算法。路由参数、query 和正文都是借用；需要在异步阶段使用的内容，必须先转换为自有命令、条件值或有限头部副本。

[服务器能力查询](WIRE.md#服务器能力)通过预检和就绪检查后直接用选择器持有的 [ServerInfo](../../application/ports/ServerInfo.h) 生成缓冲响应。它仍占用 HTTP 请求名额，但不提交后台任务。

多数控制操作使用 [makeIdentityStream](IdentityStream.h)，它接收 dispatcher、自有 RequestId、RequestContext 或 VisitorContext、正文种类、parser、formatter、ready 回调和错误映射函数。需要通知在途任务的操作还可提供取消回调。每次进入流式回调都会建立一份 [AsyncRequestState](internal/AsyncRequestState.h)。收齐请求后，状态拒绝 trailer，再检查 ready，解析正文并最多提交一次任务。

```mermaid
sequenceDiagram
    participant H as HTTP owner loop
    participant D as Dispatcher
    participant W as Worker
    H->>H: 安全预检、复制输入、收齐正文
    H->>D: submit(command, completion)
    alt 同步拒绝
        D-->>H: SubmitError，无完成回调
    else 接纳
        D-->>H: AcceptedTask
        D->>W: 执行业务
        W-->>D: 结果
        D-->>H: 延后完成回调
        H->>H: 核对任务 ID 和交换状态，再转换响应
    end
```

同步拒绝没有完成回调。接纳后保存 TaskHandle，dispatcher 必须在所属 loop 延后恰好完成一次，不能在 submit 内同步回调。完成时先核对任务 ID 和 writer 是否仍活动，再调用 formatter。`mapError` 只处理已接纳任务的业务错误，同步提交拒绝保持公共映射。格式转换不负责事务或重试。

完成闭包只弱引用 HTTP 状态，不持有 writer。若请求已经结束，迟到结果直接销毁，不再格式化成功结果，尤其不能序列化迟到的登录凭据、邀请码、分享链接令牌或短期访问令牌。错误任务 ID 会中止交换；重复完成不会生成第二份响应。接纳后抛异常且不给句柄属于 dispatcher 违约，HTTP 无法补建取消和完成关系。

创建目录使用独立 [CreateDirectoryHandler](CreateDirectoryHandler.cc)，以保留 `CreateDirectoryAttempt` 事务诊断。它同样只提交一次，并将 request ID、task ID、可选 attempt、取消／错误及交付时 HTTP 是否活动传给 `DirectoryTaskObserver`。观测异常不会改变业务结果。

## 收体与秘密缓冲

公共异步桥接的 JSON 请求使用固定 64 KiB 容量的 [ExchangeBuffer](internal/ExchangeBuffer.h)，避免扩容留下旧正文副本；无正文模式不分配正文空间。解析／提交返回、拒绝、取消和析构时清理所持正文。命令中的密码等值继续由只移动的秘密类型拥有，不能保存指向原请求的视图。

JSON 响应先检查 512 KiB 上限，再复制到自有固定缓冲并清零临时正文。producer 每次最多取 writer 允许的 64 KiB，取出的区间立即清零，取消时清理剩余部分。[HttpStreamSender](../../../third_party/muduox/muduox/net/router/HttpStreamSender.h) 负责部分接纳、WouldBlock 和 writable 恢复；请求状态保留 sender 到结束或取消。

这些清理只覆盖 transport 管理的存储，不能保证 JSON lexer、sender、连接或内核中的所有副本被擦除。Bearer 登录、邀请与分享的创建和回看、token 模式兑换只把令牌写入最终成功正文。Cookie 登录和 cookie 模式兑换把令牌写入最终 Set-Cookie。其清除响应策略与构造失败限制见[安全说明](SECURITY.md#哪些响应清除-cookie)。

## 查询和撤销登录

[HttpApi](HttpApi.cc) 将列表、单撤和退出其他登录作为无正文请求交给 [SessionManagementDispatcher](../../application/ports/SessionManagementDispatcher.h)。选择时把目标路径参数解析为自有 SessionId。每个请求只提交一个命令，退出其他登录由应用在一次事务中完成，无需先取列表再逐条提交。

[身份用例](../../application/identity/IdentityService.cc) 在同一快照内确认请求方和可见登录。HTTP 只核对列表结构、顺序及当前项，按该快照返回，不用发送时刻再次过滤。撤销时，取消尚未开始的任务可以阻止写入。事务一旦开始，超时或断连后仍可能提交。迟到结果只释放任务资源，提交未知或丢失回执后的处理见[管理本人登录](WIRE.md#管理本人登录)。

## 事件查询与统计

[ActivityHandler](internal/ActivityHandler.cc) 用 `makeIdentityStream` 接收四种无正文 GET。选择器把路径目标、筛选和已验签的位置复制到命令。本人和指定成员共用 `SecurityEventsCommand`，审计用 `AuditEventsCommand`，统计用 `StorageStatisticsCommand`。每次读取只投递一次，统计直接从一个快照取得全部计量，无需拼接概况、预算和上传查询。

[响应转换器](internal/ActivityResponse.cc) 在所属事件循环上核对页序、筛选和末项位置，再对应用返回的续页位置签名。签名器与调度器须覆盖在途回调。每页独立读取，等待客户端翻页期间不保留事务。若等待结果时 HTTP 已超时，排队查询可取消，已运行的任务仍需交付完成通知并释放资源，迟到结果不会再次发送。

## 回看邀请码与审计提交

`POST /api/v1/admin/invites/{invite_id}/reveal` 通过公共异步入口提交一次 `RevealInviteCommand`。[身份服务](../../application/identity/IdentityService.cc) 在读快照内确认管理员和邀请可见性，关闭快照后解密，再在写事务中复核同一操作者、目标可见性、摘要及密文。若期间发生注册消费或撤销，成功响应采用最终事务中的使用次数和撤销时间。若邀请已删除，回看返回 404。

审计提交确认后，应用才交付 `RevealedInvite`。HTTP 先核对任务与交换状态，再核对返回的邀请 ID，最后由[响应转换器](IdentityResponse.cc) 校验元信息并追加原码。提交未知时返回 500 `COMMIT_OUTCOME_UNKNOWN`，正文不含原码。断连或超时后，即使审计已提交，迟到的原码也随结果释放。审计记录只能证明服务端处理了回看请求，无法证明管理员收到了响应。

## 上传如何暂停输入

[UploadStream](UploadStream.cc) 用 prepare → feed → finish 串起一次 PATCH。prepare 异步检查身份、偏移和写资格；完成前 body 回调返回 0，表示暂时不能消费输入。成功取得流后才调用 resumeBody。收到 100 Continue 只代表可以继续发送正文，不代表 Session 或写资格已通过业务验证。

每个交换分配一个 64 KiB `TransferBlock`，最多一个在途文件任务。feed 接纳后移交唯一缓冲；同步拒绝必须保留缓冲。完成回调核对任务 ID，并取回同一个块后才继续输入。HTTP 计数的 consumed 是交给 feed 的字节数，最终持久化偏移仍需 finish 确认。

正文收齐且所有 feed 完成后，只提交一次 finish。确认返回的偏移与声明长度一致，才发送 204 和 Upload-Offset。新 PATCH 在路由阶段检查 ready；已接纳的请求可在 HTTP 停止宽限期内继续 feed／finish。

prepare／feed 拒绝时可能还留有未消费输入。小型错误响应自行处理 start、write、finish；发送完后中止输入并关闭连接，让框架排空已提交的输出，避免尾部字节被当作下一条请求。只有授权后的 `PatchOffsetConflict` 变体可公开当前 offset。

取消会尝试取消任务并取消流，不自动执行逻辑 DELETE。迟到 prepare 即使带来流也要取消；缓冲和实际文件清理仍按 runtime 的任务完成规则释放。HTTP 请求结束不表示磁盘写入、同步或元数据确认已经结束。

## 内容加密与传输

[启用文件内容加密](../../../deploy/README.md#选择文件内容的存储方式) 后，客户端仍发送原始文件字节，无需提供密钥或对齐磁盘块。HTTP 层按原文字节计算偏移、长度和速率额度。服务端负责加解密，文件名、长度和摘要等元数据仍需单独保护。对外传输仍需 HTTPS。

PATCH 可以在加密块中间结束。文件适配器先同步候选数据，元数据事务再确认偏移和对应的块版本。遇到断连或 `COMMIT_OUTCOME_UNKNOWN` 时，客户端用上传 HEAD 读取已确认的 `Upload-Offset`，从该位置续传。服务端如何处理未确认的尾部见[确认一次 PATCH](../../infrastructure/storage/local/CONTRACTS.md#确认一次-patch)。

下载时，文件适配器[验证与读取范围相交的块](../../infrastructure/storage/local/CONTRACTS.md#内容格式与随机读取)，只交付请求范围内的原文。附件 HEAD 无需读取文件正文。预览 HEAD 仍需认证并探测文件前缀。局部 Range 成功也只证明该范围可读。认证失败时，本次读取的数据不会交给 writer。若响应头已经发出，客户端可能收到 200 或 206 后连接中断，需核对实际接收长度。

## 预览探测与正文读取

普通及分享预览每次都重新授权。GET 先申请正文名额，因此即使条件可能命中，也可能先收到 429 或 503。HEAD 不占正文名额，仍需调度文件检查和探测。撤销登录或分享会阻止后续使用该资格的请求，已经获准的流可继续读取，并保留原有名额直到清理完成。

[下载执行器](../../runtime/UploadExecutor.cc) 在磁盘线程借用同一读取句柄，通过 [PreviewProbe](../../domain/transfer/PreviewProbe.cc) 从原文零偏移开始识别。空文件无需读盘取样。首块足以判型时不再追加读取。遇到大标签或远端轨道时，根据已验证的结构偏移读取相应块，跳过的媒体数据无需逐块读取。

[单次预算](../../domain/transfer/PreviewInput.h)包含首块，最多读取 16 个对齐的 32 KiB 块，共 512 KiB，末块按实际长度缩短。最多检查 1024 个结构、8 层嵌套和 64 条轨道。500 ms 单调时钟预算在读取与解析之间检查，不能强制中断已经开始的磁盘调用。各次 HEAD、GET 和 Range 不共享探测结果。

预算耗尽或无法识别返回 415。已发生的短读、文件缺失或认证失败按完整性错误处理，不转换为格式不支持。探测字节不进入响应或网络速率结算。后续正文按客户端请求的原文偏移读取，见[在线预览](WIRE.md#在线预览)。

## 下载如何等待输出

[DownloadStream](DownloadStream.cc) 收齐无正文请求后异步打开文件。普通和分享入口都传递读取用途，附件使用 `ContentPurpose::Attachment`，预览使用 `ContentPurpose::Preview`。应用和 runtime 完成授权、GET 准入、文件检查及所需的[预览探测](WIRE.md#在线预览)。探测和额度的关系见[预览探测与正文读取](#预览探测与正文读取)。

打开回调先核对任务、节点与用途，再求值条件和范围。处理结果时必须同时检查读取流和字节额度。

| 打开结果 | HTTP 处理 |
| --- | --- |
| `PreviewUnsupported` | 不应附带流或额度。直接返回 415，跳过条件和范围 |
| 支持的 HEAD | 只有描述，无流、无额度。即使不占正文名额，仍可能因工作队列过载而失败 |
| 支持的 GET | 必须同时取得流和额度。即使结果为 304、412、416 或空文件，也要释放两者 |
| 用途或资源组合错误 | 清理已交付的资源并返回 500 |

下载同样只保留一个 64 KiB 块和一个在途 pull。pull 接纳后移走唯一缓冲，回调必须归还同一块及要求的长度。writer 完全接纳当前块后才读取下一块。`WouldBlock` 表示输出暂不可继续，不是失败；`acceptedBytes` 仍可能大于零，必须推进偏移并调用流的 consumed，保留未接纳部分等待 writable。零字节不报告进展。

发送分别记录 start、write、finish 等待阶段，不重新读取已经交给 writer 的字节。取消回调可能在安装时或 consumed 内同步触发，因此代码先保留局部流所有权，终止时清除回调再取消流，避免重入销毁正在调用的对象。已被 writer 接纳的字节无法撤回，也不等于客户端已收到。

错误发生在响应开始前，可转换为错误表示；开始后只能 abort，不能追加 JSON。迟到 open 的流仍取消，迟到读结果不再发送或触发新读。HTTP 不自行管理文件读取 pin 或运行时流名额；这些资格的实际释放由 runtime 在底层工作结束后完成。

## 容量和期限

[HttpApiOptions](HttpApi.h) 控制请求数量与部分阶段期限。它们只能收紧，不能扩大或禁用；时间须为有限正值。全局 InFlightLimiter 在安全检查后限制健康与业务请求，默认最多 128 个，允许 1～128。HTTP 名额在交换结束或最后一个属性副本释放时归还，与 worker 任务名额独立。HTTP 超时后，新请求可能已有 HTTP 名额，但旧任务仍占 worker 槽位。

| 项目 | 默认值 |
| --- | --- |
| JSON／控制操作正文、等待响应 | 15 秒、30 秒 |
| 上传 PATCH 正文、等待响应 | 300 秒、60 秒 |
| 内容 GET／HEAD 等待响应 | 21600 秒 |
| 全局 headers、idle、write、close | 15、60、3600、5 秒 |
| 全局正文上限／输出高水位 | 8 MiB／1 MiB |

路由另施加 JSON 64 KiB 或无正文 0 的限制；内容下载不使用控制 JSON 的 30 秒响应期限。路由属性合并保留更严格的限制，框架自身的头部和解析限制继续生效。

正文超时由框架返回 408；等待结果的 response 超时为框架 500，不是 504。定时器无法中断外部 worker 的阻塞操作。muduox 在收齐正文后等待结果时暂停读取，远端 FIN 可能暂时不可见，因此取消依据实际观察到的断开、超时或停止事件，不能把“未立刻发现断开”当作任务尚未执行。

## 停止与取消

取消请求时，HTTP 幂等清理正文、sender 和自己的任务句柄，尝试 `cancelBeforeStart()`。句柄销毁本身不取消任务。三个结果分别表示：

| 取消结果 | 后续责任 |
| --- | --- |
| Cancelled | 排队任务不再执行，但完成回调仍须交付并消费 |
| AlreadyRunning | 工作继续，不能强行中断最终事务或推断回滚 |
| AlreadyTerminal | 已形成结果，但完成处理和名额归还可能尚未结束 |

已接纳任务的 CancelledBeforeStart 完成在 HTTP 仍活动时映射为 503。parser、ready、submit 或异步结果转换中的异常会终止交换，不保证 JSON 错误体。提交未知返回独立的 COMMIT_OUTCOME_UNKNOWN；调用者应先确认结果，不能因超时、断连或发送失败直接重试写入。

服务停止要保留 loop 和外部依赖，直到 HTTP 清理、完成回调与 worker 退出都结束。上传／下载取消后仍可能有文件关闭或尾部清理任务。这个屏障以及实例锁的释放由 [runtime](../../runtime/DESIGN.md#停止顺序和锁的寿命) 负责，不能只等待 `HttpServer::stop` 回调就销毁所有资源。

### 注销受理后的断连

本人及管理员的单项注销 POST 都只提交一次 `RequestAccountDeletion`。请求正文中的密码由 `PasswordInput` 随命令移交，HTTP 只等待受理快照。事务提交后，持久清理任务由 runtime 继续推进，客户端断开或响应超时都不能撤销它。

收齐正文并等待应用结果时，muduox 会暂停读事件，客户端断连可能到下一次写出或响应期限才被发现。如果 HTTP 已结束，迟到的完成回调仍须退休，不能再次发送 202 或清除 Cookie。若已开始写响应，writer 接纳字节也不代表浏览器收到清除头。管理员按原 ID 查询的方式见[永久注销账户](WIRE.md#永久注销账户)。

## 请求关联与观测

[RequestTrace](RequestTrace.cc) 使用连接／交换编号，通过注入的 RequestIdentity 生成服务端请求 ID，忽略客户端同名头，不维护全局交换表。committed 表示响应提交，finished 表示交换终态；二者都不能证明客户端接收成功。底层响应头策略失败的兜底路径也不保证关联头完整。

route 字段根据登记路径形状生成静态模板，去除 query；未知路径记为 unmatched。即使鉴权或解析失败也不向 sink 传原始 target、headers、body 或秘密。成员安全记录只记 `/api/v1/admin/users/:user_id/security-events`，不记录成员 ID、查询游标、User-Agent 或事件详情。模板匹配仅用于观测，不是路由授权结果。sink 必须非阻塞且限制队列大小；日志存储、审计事务和日志丢弃策略不由 transport 实现。

## 浏览任务与签名器寿命

六类排序列表、上传历史查询、回收站详情和原路径恢复均经 `makeIdentityStream` 接入 `BrowseDispatcher`。选择器只解析有限参数和验证内存签名；数据库与路径解析留给 worker。参数和正文形成自有命令，输出仍使用同一 owner-loop writer 和部分写入状态。

Browse 任务同样区分 HTTP 完成和外部任务退出。取消、超时或停止后的迟到结果不会再次序列化、签名或发送；签名器及 dispatcher 的借用寿命必须覆盖所有回调退休。页面过大时不发送部分成功，也不生成跨过未返回项的游标。上传变更结果包含必填 UploadPresentation，来自 runtime 的同一授权快照。HTTP 只消费该结果，不串接第二个任务；已确认写入后展示读取失败的 CommitOutcomeUnknown 原样映射为 500，不能据此推断写入回滚。

上传历史删除通过 [HistoryDeletionDispatcher](../../application/ports/HistoryDeletionDispatcher.h) 投递。读取历史时，[BrowseService](../../application/browse/BrowseService.cc) 在同一快照核对所有者与删除证据。文件清理可能还需要底层记录，HTTP 不能据此推断上传仍可见。[BrowseHandlers](BrowseHandlers.cc) 只把按创建键查找的 NotFound 映射为空页，原 ID 查询仍返回 404。授权错误等其他失败保留原语义。

分享列表和访客子项使用 [ShareDispatcher](../../application/ports/ShareDispatcher.h)。每次翻页都重新授权。[分享响应](internal/Sharing.cc) 核对末项与续页位置后再签名。精确键查询不生成游标。

## 批次如何停止

批量删除邀请和批量撤销共用目标解析及取消机制。两者分别通过 `HistoryDeletionDispatcher` 和 `ManagementBatchDispatcher` 提交。分享的批量撤销与删除使用不同的 ShareBatch 动作，均提交给 ShareDispatcher。[批量处理器](internal/BatchHandler.cc) 按输入顺序核对逐项结果的 ID，数量或顺序不符时拒绝生成成功回执。

执行器每次只处理一个目标，每项在独立事务中完成。上述批次从首项开始计算 5 秒单调时钟预算，项间检查期限并让出元数据 worker。预算耗尽时保留已有结果，将剩余项标为 `NOT_EXECUTED / BUDGET_EXCEEDED`。这段预算与 HTTP 收体和响应期限分别计时。[批量进度实现](../../application/batch/BatchProgress.h)

[保存分享副本](WIRE.md#保存分享副本)通过 `ShareActionDispatcher` 提交一次 `SaveSharedNodes`。5 秒预算从整批预检开始。预检快照不预留名额，每项写事务重新验证访问资格与复制条件。[保存处理器](internal/BatchHandler.cc) 核对回执数量及各位置的源 ID。提交未知时保留该项及未执行余项的 `COMMIT_OUTCOME_UNKNOWN`，不会重放命令。

批量写入在选择路由时创建每请求的 `BatchStopSignal`，把同一信号交给命令和 HTTP 取消回调。断连、响应超时或停机触发取消时，HTTP 请求停止后续目标，并通过任务句柄尝试取消尚未开始的首项。已经运行的事务可以完成。dispatcher 负责在所属 loop 交付整批的唯一完成回调，HTTP 仅在交换仍活动时序列化结果。shutdown 仍需等待执行器退休和清理通知。

## 正文如何等待账户速率额度

PATCH 和内容 GET 分别申请上传和下载名额。每个方向独立检查账户与实例上限，上传名额用尽时，下载仍可使用空闲的下载名额。两个方向共享磁盘工作队列，队列满仍可能返回 503。内容 HEAD 也要授权和检查文件，但不占正文名额。上传登记与正文准入分别计数，见[上传登记容量](WIRE.md#上传登记容量)。

成功的 PATCH 准备和内容 GET 打开结果各携带一个 `TransferByteAllowance`，即使不限速也使用同一接口。Cookie、Bearer、多文件和多设备共享同账户同方向的预算。[TransferRateBucket](../../runtime/TransferRateBucket.h) 同时检查账户和实例两层预算。共享有限的实例带宽时，runtime 先在可运行的账户间轮转，再在账户内的流之间轮转。任一层不足一个字节时，HTTP 等待唤醒。HEAD 和控制 JSON 不计量。

PATCH 对当前可见片段申请最多一块的额度，只复制获准的前缀。feed 接纳后按该前缀结算，拒绝则结算零字节。下载（含 Range）按当前块的剩余长度申请额度，只将获准片段交给 writer，按实际 acceptedBytes 结算。未写出的块尾留给下一次写入。如果 writer 在 write 调用中同步触发中止，下载状态保留借出的块，等 write 返回后先按 acceptedBytes 结算并通知读取流，再清理资源。额度为零时等待 owner loop 的一次性唤醒；网络输出受阻时等待 writable。取消和迟到的打开结果都要关闭额度并退休流。

在线修改账户速率会更新活动流。下调并发只影响后续准入。等待额度期间仍占并发名额，PATCH 正文及内容响应仍受各自绝对期限约束。低速或多流共享时可缩小 PATCH，下载可用 Range 分段；请求级超时后按已确认偏移或已收到的范围恢复。

断连后，runtime 仍需完成在途文件工作、处理未确认的尾部并关闭句柄。此时 HEAD 可能已经能读取持久偏移，而同一上传的新 PATCH 仍返回 `UPLOAD_BUSY`。等旧流释放名额后重新 HEAD，按最新偏移续传。

## 分享下载

[分享入口](internal/Sharing.cc) 先将访问令牌、可选账户凭据、节点、读取用途和 metadataOnly 转为自有值。每次 GET 或 HEAD 都通过 [ShareExecutor](../../runtime/ShareExecutor.h) 提交 OpenSharedDownload。取得 OpenedDownload 后复用[下载状态机](DownloadStream.cc)，条件求值、短写、等待可写和释放读取流的规则与普通下载一致。

附件和预览（包括各次 Range GET）共用下载名额。默认实例总上限为 8，每账户 4，匿名合计 3。匿名访客跨链接共享匿名并发和速率预算，已登录访客与本人其他设备共享账户预算。两种访问都不占用分享者的个人额度，除非访问者就是分享者。实例满优先返回 503，匿名池或访问者账户满返回 429 `DOWNLOAD_CONCURRENCY_LIMIT_REACHED`。两种拒绝都不保证返回 Retry-After。HEAD 不占正文名额。GET 即使最后没有正文，也要释放打开时取得的名额。

撤销、到期、移出范围或删除会阻止后续打开。已获准的单次读取可继续，断连、停机和内容读取失败仍按通常路径取消。超时后迟到的打开结果也要关闭额度、取消读取流，不再写响应。

| 参考统计 | 通知时机 |
| --- | --- |
| access_count | [分享执行器](../../runtime/ShareExecutor.cc)取得兑换结果中的 `ShareGrant`。密码挑战、查询根、翻页和保存均不通知 |
| download_count | 仅计分享附件。writer 首次实际接受非零文件正文时，HTTP 调用一次 `downloadStarted`。短写后继续发送不重复通知。HEAD、空文件、304、412、416、错误正文和正文前失败均不计 |

分享附件每次新的 Range GET 都可能计一次。预览和保存不触发下载计数。执行器只在没有待处理元数据任务、没有在途计数且未停机时尝试提交。通知丢失后不重试，也不占用清理槽。统计不能证明客户端收到了完整文件，迟到通知不能恢复已删除记录。
