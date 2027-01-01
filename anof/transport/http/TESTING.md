# HTTP 测试导航

修改协议时先选转换器测试，修改路由或回调时再看真实 HTTP 交换测试。两层有时断言同一个状态码，但前者证明字段和映射规则，后者证明请求确实经过对应入口、未提前提交任务、响应和清理顺序正确，不能仅按名称相似就删掉一层。模块职责见 [README](README.md)。

## 选择覆盖范围

[tests/CMakeLists.txt](tests/CMakeLists.txt) 通过根目录的共享 Boost.Test helper 注册 19 个可执行目标，逐目标显式设置 unit／http 标签和 30 秒 CTest 超时，浏览器安全、Browse 协议和活动协议目标另带 security 标签；这些测试使用假应用端口，真实回环网络用于验证 HTTP 组件，不等同于真实存储／runtime 集成。公开头的独立编译检查是构建目标，不作为运行测试计数。注册约定统一见[项目测试说明](../../../tests/README.md#添加或整理测试)。

| 目标与源码 | 主要覆盖 |
| --- | --- |
| `anof_http_activity_protocol_unittest`：[ActivityProtocol_unittest.cc](tests/ActivityProtocol_unittest.cc) | 事件类型与视角、时间边界、验签后的字段检查、同微秒顺序、继承设置和加密存储计量 |
| `anof_http_browser_security_unittest`：[BrowserSecurity_unittest.cc](tests/BrowserSecurity_unittest.cc) | 永久注销与任务分页、常规批量写入、分享管理、密码挑战、保存副本与原生预览、管理员概况与实时占用、断连和超时、Cookie 清除与保留、Host/Origin/CSRF、服务器能力、会话管理、登录/注册、me 实例 ID、上传与下载 |
| `anof_http_drive_protocol_unittest`：[DriveProtocol_unittest.cc](tests/DriveProtocol_unittest.cc) | Node/Trash 条件种类、严格 JSON/查询/游标、Trash DTO、上传删除证据、GC/节点统计和错误映射 |
| `anof_http_drive_handlers_unittest`：[DriveHandlers_unittest.cc](tests/DriveHandlers_unittest.cc) | 八个类型化入口、异类条件交应用、成功头/204、过载/停止/迟到/超时、共享容量和 keep-alive |
| `anof_http_download_protocol_unittest`：[DownloadProtocol_unittest.cc](tests/DownloadProtocol_unittest.cc) | 条件优先级、重复头、Range/If-Range、Unicode 附件名、14 种预览媒体类型与安全头、HEAD/304/416、合成 1 TiB 长度 |
| `anof_http_download_handlers_unittest`：[DownloadHandlers_unittest.cc](tests/DownloadHandlers_unittest.cc) | 普通与分享的附件及预览 GET/HEAD、附件首段正文计数、授权前隐藏元信息、单块所有权与 consumed、迟到/取消/停止、真实 writer 背压恢复与取消 |
| `anof_http_transfer_protocol_unittest`：[TransferProtocol_unittest.cc](tests/TransferProtocol_unittest.cc) | 上传/storage JSON、条件、游标、DTO/头与错误分类 |
| `anof_http_upload_handlers_unittest`：[UploadHandlers_unittest.cc](tests/UploadHandlers_unittest.cc) | 上传与历史入口、创建/完成各 disposition 的展示数据、删除后查询/改投目标、未知结果、HEAD、PATCH pause/resume、单块所有权、迟到/取消/停止、错误关闭及 keep-alive |
| `anof_http_account_writes_unittest`：[AccountWrites_unittest.cc](tests/AccountWrites_unittest.cc) | 五个写入口的条件/命令/可信来源、DTO/204、错误映射、收体/任务容量、强制与优雅停止、提交异常恢复及 keep-alive 隔离 |
| `anof_http_account_reads_unittest`：[AccountReads_unittest.cc](tests/AccountReads_unittest.cc) | 四个账户管理读取入口、上下文/scope、用户游标、ETag、凭据/输入/方法、应用错误、容量及超时隔离 |
| `anof_http_account_protocol_unittest`：[AccountProtocol_unittest.cc](tests/AccountProtocol_unittest.cc) | 三类 If-Match、绑定保留、账户字段/嵌套额度边界、用户分页、账户 DTO/ETag 及操作错误映射 |
| `anof_http_identity_handlers_unittest`：[IdentityHandlers_unittest.cc](tests/IdentityHandlers_unittest.cc) | 六个身份/邀请操作的真实 loopback 请求、可信来源、匿名隔离、秘密成功响应、409/429/503、方法/输入拒绝及阶段取消 |
| `anof_http_reads_unittest`：[ReadHandlers_unittest.cc](tests/ReadHandlers_unittest.cc) | 四条读取路由的真实 loopback 请求、凭据/参数、DTO/游标、方法/期限/容量及迟到结果隔离 |
| `anof_http_identity_stream_unittest`：[IdentityStream_unittest.cc](tests/IdentityStream_unittest.cc) | 公共桥接的 loopback 交换、分块响应、取消/迟到、异常、秘密缓冲和任务夹具语义 |
| `anof_http_identity_protocol_unittest`：[IdentityProtocol_unittest.cc](tests/IdentityProtocol_unittest.cc) | 身份请求与 peer 校验、时间边界、DTO、秘密隔离、分页大小及错误映射 |
| `anof_http_protocol_unittest`：[Protocol_unittest.cc](tests/Protocol_unittest.cc) | 凭据/内容头、JSON 结构、Unicode、字节和时间边界、完整成功对象、错误映射及 muduox 序列化 |
| `anof_http_api_unittest`：[HttpApi_unittest.cc](tests/HttpApi_unittest.cc) | 真 HTTP 健康检查、404/405、请求 ID、头部拒绝、路由限额、容量归还、keep-alive 和框架错误 |
| `anof_http_create_directory_unittest`：[CreateDirectoryHandler_unittest.cc](tests/CreateDirectoryHandler_unittest.cc) | 真 HTTP 加可控 dispatcher，验证分片/chunked/Expect/trailer、一次提交、延后结果、201/401/503/507、取消、超时、迟到结果、停止和故障注入 |
| `anof_http_browse_protocol_unittest`：[BrowseProtocol_unittest.cc](tests/BrowseProtocol_unittest.cc) | 六类排序参数、签名游标严格解析/篡改/轮换、邀请 as_of、历史路径/字段过滤、响应字节上限与缩短页 |
| `anof_http_public_headers_check` | 二十三个头文件在独立翻译单元中编译，检查 include 自足性 |

## 执行一个组件回归

先按[构建说明](../../../BUILDING.md#测试)准备 C++ 测试依赖与已验证的 SQLite 安装。下面从源码根目录执行，只构建并运行浏览器安全组件，另编译公开头；不会启动生产实例：

```sh
cmake --preset debug-tests
cmake --build --preset debug-tests --target anof_http_browser_security_unittest anof_http_public_headers_check --parallel 2
ctest --preset debug-tests -R '^anof_http_browser_security_unittest$' -j 1
```

Release 使用对应的 release-tests preset，顺序执行，不与 Debug 共用资源并发运行。普通 debug／release preset 关闭测试。运行整个 HTTP 组件组之前，须先构建表内全部测试目标，再以 `^anof_http_.*_unittest$` 选择 CTest，并排除 integration 标签，避免名称相近的跨模块测试混入。构建环境和完整测试命令以[项目测试入口](../../../tests/README.md#执行)为准，本页不维护第二份依赖安装步骤。

## 夹具如何控制异步过程

网络测试绑定 `127.0.0.1:0`，读取系统实际分配的端口，使用有限数据、事件定时器和显式完成 gate。gate 是由测试决定何时交付结果的门控点，可稳定检查“尚未完成时不能响应”等行为，无需阻塞 sleep。等待复用 [EventLoopWait](../../../tests/support/EventLoopWait.h)，通常上限 3 秒、轮询 1 毫秒，并保留真实调用位置的诊断。

[IdentityDispatcherFixture](tests/IdentityDispatcherFixture.h) 用 Queued、Password、FinalTransaction、Ready、Delivered 阶段模拟任务。同步拒绝不回调，接纳结果延后交付，名额到回调返回才归还，销毁句柄不自动取消。它不创建真实密码线程或事务。[UploadTestSupport](tests/UploadTestSupport.h) 和 [DownloadTestSupport](tests/DownloadTestSupport.h) 门控 prepare／feed／finish／pull，检查唯一缓冲移交、归还和迟到结果处理。

生命周期测试刻意覆盖 HTTP 名额归还而 worker 槽位仍占用、取消已排队结果、最终事务不能取消、强制／优雅停止、keep-alive 上下文隔离，以及 ready／提交／观测异常。错误 task ID 和重复 completion 是端口违约故障注入，用于验证防御路径；它们不改变“接纳后延后恰一次完成”的端口要求。writer 弱引用到期只证明这些回调没有强留请求状态，不是通用内存泄漏检测。

### 如何验证注销后的迟到完成

[BrowserSecurity 回环测试](tests/BrowserSecurity_unittest.cc) 将可控任务推进到最终事务阶段并准备好受理快照。超时用例先观察 `ResponseTimeout`，再交付结果，检查客户端收到的字节不再变化。断连用例先用 TCP RST 关闭客户端，再交付结果。两例均检查已进入最终阶段的任务未被取消、只提交一次、完成回调和 HTTP 交换各结束一次，以及后续管理员查询能取得释放的名额。夹具模拟受理结果，持久清理任务是否跨重启继续需要真实实例验证。

## 背压与集成边界

下载测试对附件和预览分别使用最多 8 MiB 的合成内容、64 KiB 输出高水位，并暂缓回环客户端读取，检查实际 write WouldBlock、部分 acceptedBytes、保留块余量、恢复发送及等待 writable 时取消。start WouldBlock 和 finish WouldBlock 没有同等覆盖；固定长度响应不发送 chunked 终结帧。普通 JSON 和上传小响应的状态机测试也不能替代真实 writer 背压证据。

协议中的 1 TiB 使用合成长度检查，不创建该大小的测试文件，也不证明大文件性能。组件 fake 和原始 HTTP 交换不能证明真实 SQLite 权限／事务、TLS 代理、浏览器 Cookie 接收或所有 worker 的退出屏障。相应流程由[集成测试](../../../tests/integration/CMakeLists.txt)、[部署测试](../../../tests/deployment/README.md)负责服务端联调。

签名夹具只模拟原始 payload 与标签的关联和失效，不实现生产密码学。真实 HMAC 与实例密钥寿命由 crypto/runtime 测试验证；HTTP 夹具通过不代表 SQLite、进程、TLS 或浏览器端到端验收。

## 会话管理与服务器能力

[浏览器回环](tests/BrowserSecurity_unittest.cc)通过[会话调度替身](../../../tests/support/SessionManagementFixture.h)控制接纳与完成。升降签发上限、真实事务及已撤销凭据的再次使用另有进程和集成测试。

| 排查场景 | 测试入口 |
| --- | --- |
| 能力响应意外依赖账户 | `serverInfoIsIndependentOfIdentity` 核对匿名、Cookie、Bearer 的相同响应，检查十项能力、错误凭据、无摘要调用和无投递 |
| 列表丢项或标错当前登录 | `listMixedLoginsKeepsCurrentMarker` 核对两种访问视角。[身份协议测试](tests/IdentityProtocol_unittest.cc)检查 128／129 条、同刻排序、重复 ID 与唯一 current |
| 撤销清错 Cookie 或发生重试 | `sessionManagementRejectsBeforeSubmission`、`revocationKeepsCurrentCookie` 和 `revokeOthersRetiresOnceAfterTimeout` 覆盖来源保护、空正文、目标、204、限流、拒绝、提交未知和迟到完成 |
| Cookie 到期与服务器不一致 | [身份协议测试](tests/IdentityProtocol_unittest.cc)用固定时刻验证两天期限和不足一秒的余量。[浏览器集成测试](../../../tests/integration/HttpBrowserSecurity_unittest.cc)按请求两端的 UTC 和 expires_at 核对 Max-Age，验证到期边界及不续期 |
| 重启降额、竞争最后一个名额、已撤销凭据查询能力 | `anof_session_management_process_test` 运行[真实服务](../../../tests/deployment/session_management.py)。[身份执行器](../../../tests/integration/IdentityExecutor_unittest.cc)验证登录与撤销交错 |
| 跨账户隔离、重复撤销和零变化 | [TLS 代理测试](../../../tests/deployment/tls_proxy.py)核对同一账户的两种凭据与另一账户。[会话仓储测试](../../infrastructure/persistence/sqlite/tests/SqliteSessionManagement_unittest.cc)核对事务和审计 |

## 安全记录与存储统计

| 要核对的行为 | 测试入口 |
| --- | --- |
| 显式名称的 UTF-8 字节边界、重复字段、浏览器匹配顺序、超长或重复 User-Agent | [身份协议](tests/IdentityProtocol_unittest.cc)和[直连登录](tests/IdentityHandlers_unittest.cc) |
| 可信代理、非法输入零投递、游标篡改、注销后来源隐藏、管理字段、预算错误和超时后的迟到完成 | [浏览器回环](tests/BrowserSecurity_unittest.cc)中的 `proxyLoginCarriesVerifiedOriginWithoutEcho` 和 `activity` 开头的用例。用受控调度器区分排队取消和运行中完成 |
| 保留期边界、两页间清理、重启后的旧游标 | [真实 HTTP 身份测试](../../../tests/integration/HttpIdentity_unittest.cc) |
| 跨账户及跨目标拒绝、同内容独立上传、复制及保存的共享引用、回收与还原、加密开销及上传预留 | `anof_activity_process_test` 运行[真实进程](../../../tests/deployment/activity.py)。[文件管理集成测试](../../../tests/integration/HttpDrive_unittest.cc)另对照 GC 前后的统计和预算 |

定位翻页失败时，先用[活动协议测试](tests/ActivityProtocol_unittest.cc)排除格式和字段错误。回环测试控制命令及返回值，真实签名密钥、身份复核和保留期过滤需在集成测试中核对。

## 登录失败与邀请历史

[浏览器回环测试](tests/BrowserSecurity_unittest.cc) 通过受控的[邀请回看](../../../tests/support/InviteHistoryFixture.h)和[分享、历史删除与概况夹具](../../../tests/support/ShareDispatcherFixture.h)交付结果。登录用例核对两种凭据模式的错误码、401 挑战头及旧 Cookie 保留。邀请用例核对单项回看和删除、匿名与越权拒绝、静态路由模板、64 KiB 与 100 项边界、重复 ID、混合回执和提交未知。超时、断连和停机用例在 HTTP 结束后交付带秘密的结果，检查回调只处理一次。

跨模块复验可按故障发生的位置选择入口。

| 场景 | 测试入口 |
| --- | --- |
| 错误密码与禁用账户的区别、保留旧 Cookie、重新启用后旧会话仍失效、登录提交未知 | [浏览器身份集成测试](../../../tests/integration/HttpBrowserSecurity_unittest.cc) |
| 部分使用、用尽、重启后回看、混合删除、时钟回拨、列表过滤以及审计提交未知时禁止返回原码和继续批次 | [身份 HTTP 集成测试](../../../tests/integration/HttpIdentity_unittest.cc) |
| 解密期间撤销、删除或退出登录，最终授权及可见性复核 | [身份服务测试](../../../tests/integration/IdentityService_unittest.cc) |
| 同源保护、原码与创建结果一致、列表和错误体脱敏、100 项有序回执、恢复实例隔离及新邀请重启后回看 | [安装冒烟测试](../../../tests/deployment/install_smoke.py) |

## Browse 路由与上传 HEAD

六类列表、回收站详情与恢复通过真实 HTTP 路由断言 Browse 命令；上传详情 GET 使用 GetUploadHistoryCommand，HEAD 使用 GetUploadCommand。两种详情均检查鉴权和未知结果，HEAD 另检查错误正文抑制。DriveHandlers 的取消、超时、强制停止和迟到完成覆盖移入回收站、原路径恢复与历史详情。

DTO 校验通过 Browse、创建键重放和移入回收站的响应函数执行。邀请列表用例将时间边界与实际输出的 `as_of` 比对。游标用例给 `created_at` 键传入已经签名的日期文本，检查接入层会拒绝十进制微秒以外的表示。

## 批量写入与注销任务分页

[BrowserSecurity 回环测试](tests/BrowserSecurity_unittest.cc) 通过实际 HTTP 路由向管理、历史删除、分享及文件批次端口提交命令。用例核对各类写入的成功字段、目标 ID 顺序、条件标签、逐项拒绝、提交未知和停止后的回执。拒绝用例检查派发计数，涵盖 Cookie 保护、重复目标、末项非法、数量与正文大小边界。断连和超时用例让首项保持运行，观察共享停止信号，再交付迟到结果并核对任务退休和交换次数。

列表用例以签名夹具翻页，检查状态筛选、授权错误、游标篡改与绑定、最大页及空末页。要检查生产端口和持久化效果，可按场景使用以下测试。

| 场景 | 覆盖 |
| --- | --- |
| 管理员 Cookie 与任务分页 | 错密、限流、混合受理、成员会话撤销、重启后分页、复用登录名及受阻任务与单查一致。[身份 HTTP 集成测试](../../../tests/integration/HttpBrowserSecurity_unittest.cc) |
| Bearer 文件操作 | 同批移动遇到重名后继续、父子依次移入回收站、恢复内容、清除子树后的节点与 Blob 计量。[文件 HTTP 集成测试](../../../tests/integration/HttpDrive_unittest.cc) |
| 提交未知与执行预算 | 用受控提交结果、授权变化和时钟推进检查执行器何时停止，以及哪些项已经生效。[身份执行器测试](../../../tests/integration/IdentityExecutor_unittest.cc)、[文件执行器测试](../../../tests/integration/DriveExecutor_unittest.cc) |
| 批量注销回执丢失 | 独立服务进程中丢弃响应正文，按原 ID 查询，重启后核对同一受理时间和唯一完成记录。[部署测试](../../../tests/deployment/account_deletion.py) |

## 管理员资源与上传冲突

[浏览器安全测试](tests/BrowserSecurity_unittest.cc) 中的 `adminQuota*`、`adminResource*`、`adminOverview*`、`runtimeRefresh*` 通过回环 HTTP 请求检查凭据、条件、两组配额边界、传输限制字段、拒绝投递和迟到完成。调度器由夹具控制，可独立模拟队列拒绝、提交未知和重复回调。

[上传处理器测试](tests/UploadHandlers_unittest.cc) 的 `registrationConflictsNeverAdvertiseAnUpload` 区分登记同名和创建键冲突，并检查响应不带 Location 或上传 ID。`uploadMutationPresentationFailurePreservesUnknownOutcome` 同时覆盖登记和完成阶段的错误回执。

### 真实实例的资源与内容测试

| 需要验证的行为 | CTest 目标与用例 |
| --- | --- |
| 管理员权限、条件更新、启动配置和重启后生效 | [anof_http_identity_integration_unittest](../../../tests/integration/HttpIdentity_unittest.cc) 的 `resource_routes_enforce_admin_and_use_loaded_configuration_until_restart` |
| 明文和加密实例的登记重名、创建键冲突、重启后改投目标 | [anof_http_upload_integration_unittest](../../../tests/integration/HttpUpload_unittest.cc) 的 `registration_conflicts_and_ready_retarget_survive_restart` |
| 非对齐续传、预算计量、跨块 Range、损坏块与可读范围 | 同一上传集成目标的 `content_protocol_keeps_logical_offsets_and_authenticates_ranges` |
| PATCH 提交结果未知时，按实际已提交的偏移继续上传 | 同一上传集成目标的 `encrypted_unknown_patch_preserves_only_the_authoritative_tail` |

这两个集成目标在[集成测试目录](../../../tests/integration/CMakeLists.txt)注册。只运行 HTTP 模块单元测试时不会执行它们。

## 传输策略、流额度与节点复制

[浏览器安全测试](tests/BrowserSecurity_unittest.cc) 通过实际策略路由检查两种凭据、CSRF、强条件、继承与显式零、重复字段、数值边界和未知提交。双连接用例让 Cookie 和 Bearer 的准备结果共享一份可控字节余额，检查取消与迟到 feed 不影响另一条连接。

[上传测试](tests/UploadHandlers_unittest.cc) 检查 429／503／409、失败后 HEAD 查偏移、部分 feed、零额度唤醒以及拒绝时退款。[下载测试](tests/DownloadHandlers_unittest.cc) 在 Range 和真实 writer 短写中比对实际接纳与结算字节，检查取消时注销待唤醒回调。[节点测试](tests/DriveHandlers_unittest.cc) 检查文件与目录复制的 201、Location、ETag，以及树预算、深度、环和未知提交的错误体。

新增容量与并发行为可按以下入口复验。

| 要核对的行为 | 测试入口 |
| --- | --- |
| 本人计数的字符串表示、三项期限、四项阈值，下载并发的本人和管理员授权、跨方向标签及重置 | [浏览器安全测试](tests/BrowserSecurity_unittest.cc) 中的 `capacitySnapshotAndDirectionalConcurrency` |
| 零额度时的绝对期限、停机撤销唤醒，登记拒绝原因及 Range 的账户与实例拒绝 | [上传处理器](tests/UploadHandlers_unittest.cc)、[下载处理器](tests/DownloadHandlers_unittest.cc) |
| 双层预算的轮转、短写退款和在线调整，上传与下载同时持有各自方向的名额 | [速率桶](../../runtime/tests/TransferRateBucket_unittest.cc)、[上传执行器](../../../tests/integration/UploadExecutor_unittest.cc)、[下载执行器](../../../tests/integration/DownloadExecutor_unittest.cc) |
| 真实进程中的四类登记上限、删除历史、同键重试、重启降额与既有期限、两账户共享实例带宽 | `anof_upload_window_process_test` 调用[上传窗口测试](../../../tests/deployment/upload_window.py)。大批量小文件和重启续传需单独运行，见[部署测试说明](../../../tests/deployment/README.md#上传容量和带宽) |
| 同账户两个凭据竞争 PATCH 名额、共享 Range 速率，5 条上传与 5 条下载并行，下载满额时区分 429、503 并允许 HEAD | [TLS 代理入口](../../../tests/deployment/tls_proxy.py) 调用[传输策略用例](../../../tests/deployment/transfer_policy.py)，还验证同一 ETag 的并发写入及跨会话续传 |

目录复制中途失败后，目标目录和审计记录的状态由[持久化契约测试](../../../tests/persistence_contract/TransferPolicyContract_unittest.cc)核对。

## 分享与来源矩阵

[浏览器回环测试](tests/BrowserSecurity_unittest.cc) 的 `allOperationsShareOriginProtectionBeforeDispatch` 对 73 条路径上的全部 98 个操作发送错误 Origin，检查 403、无业务投递、无意外 Cookie、静态路由模板和请求 ID。新增路由时需同步 [OpenAPI](../../../api/openapi.yaml)、[注册表](HttpApi.cc) 和该测试的路由矩阵。

| 排查场景 | 模块内的检查 |
| --- | --- |
| 链接需要密码或分享者改名 | `shareSourceIsReadFromEachAuthorizedResult` 和 `shareAccessFailureDoesNotIssueCookieOrRetry` 检查逐次读取来源、挑战不发 Cookie、其他错误不泄露来源 |
| 保存被拒绝或部分成功 | `saveCredentialPairsAndOrderedReceipts` 核对四种凭据组合、结果 ID 和提交未知。`saveRejectsUnsafeOrInvalidRequestsBeforeDispatch` 与 `savePreflightFailureCodes` 区分入口拒绝和应用预检失败 |
| 保存时断连 | `saveBoundedBatchRetiresAfterDisconnect` 检查停止信号与迟到完成后的任务释放 |
| 原生媒体无法打开 | `nativePreviewUsesCookieOnlyAndKeepsScope` 和 `nativeDownloadForwardsBothCookiesOnEveryOpen` 检查省略自定义头时凭据和访问范围是否正确传入 |
| 并发上限与配置不一致 | `adminOverviewDownloadDefaults` 检查实例、账户、匿名默认值 8、4、3，并保留显式实例上限 2 和账户默认值 15 |

[协议测试](tests/DownloadProtocol_unittest.cc) 核对媒体类型、inline 与 attachment 的区别及安全响应头。[下载处理器测试](tests/DownloadHandlers_unittest.cc) 验证条件、空文件、范围和错误头。`previewInvalidOpenResultsCancelBothResources` 注入异常打开结果，检查流和额度的回收。`sharedPreviewDoesNotCountAttachmentBytes` 核对分享预览等待额度后只发送所选范围，下载通知仍为零。另测停机、断连、迟到结果和[真实 writer 背压](#背压与集成边界)。

### 预览类型与原始字节

[下载处理器测试](tests/DownloadHandlers_unittest.cc)的 `newPreviewTypesKeepRawByteRanges` 分别通过普通文件、匿名分享和登录分享请求 HEAD、完整 GET 和非零 Range。夹具注入已判定的类型，检查 QuickTime 与 UTF-16 LE／BE 的响应头、原始 BOM、半个码元、If-Range 回退和实际结算字节。`sharedPreviewFailuresAndConditions` 检查条件命中前的授权、准入、探测和存储错误。

要验证文件本身能否识别，运行下表的探测和双账户进程测试。浏览器展示另需确认客户端按 BOM 选择字节序、跨段保持解码状态、200 回退时从头解码，以及 QuickTime 无法播放时仍可下载附件。

### 跨模块回归入口

| 待检查行为 | 测试 |
| --- | --- |
| 两账户兑换、保存混合选择、回执丢失与重启，明文和加密实例的 UTF-16、大 ID3、MP4、QuickTime、乱序 Range 拼接及附件摘要 | `anof_shared_preview_process_test` 运行[双账户测试](../../../tests/deployment/shared_preview.py) |
| 保存 100／101 项、1000／1001 个节点、复制深度、预检后变化、提交未知和模拟存储满 | [访客调度测试](../../../tests/integration/Visitor_unittest.cc) |
| 内容伪装与截断、加密对象认证失败、实际磁盘读取与背压 | [类型探测](../../domain/transfer/tests/PreviewProbe_unittest.cc)、[下载执行器](../../../tests/integration/DownloadExecutor_unittest.cc)、[HTTP 下载集成](../../../tests/integration/HttpDownload_unittest.cc) |
| 上传历史删除后原 ID 不可读、按键空页、迟到登记冲突和重启 | [上传 HTTP](../../../tests/integration/HttpUpload_unittest.cc)与[历史事务](../../../tests/integration/HistoryService_unittest.cc) |
| 分享配置缺项和部分覆盖、概况中的八项设置、邀请删除与注册竞争、访问者范围、附件与预览竞争名额、下载计数 | `anof_share_access_process_test` 运行[真实服务进程](../../../tests/deployment/share_access.py) |
| 验密期间撤销、短会话到期与上限、计数通知、删除后的迟到通知 | [访客调度测试](../../../tests/integration/Visitor_unittest.cc) |
| 不启动磁盘线程时仍可刷新实时占用 | [身份执行器测试](../../../tests/integration/IdentityExecutor_unittest.cc) |
| nginx 转发分享 Cookie 和访问头、双 Cookie、保存写保护、UTF-16 charset、预览 CSP、缓存、Range、撤销后拒绝、日志脱敏 | [TLS 代理测试](../../../tests/deployment/tls_proxy.py)，须配置 ANOF_TEST_NGINX 并确认注册了 `anof_tls_proxy_integration_test` |
| 明文和加密备份恢复后的旧链接失效、历史不可回看和新分享可用 | [分享维护集成测试](../../../tests/integration/ShareMaintenance_unittest.cc)与[安装演练](../../../tests/deployment/install_smoke.py) |

### 浏览器原生下载复核

回环夹具显式构造 Cookie 头。检查浏览器是否按路径自动发送 Cookie 时，使用同源 HTTPS 页面和普通下载链接，在 Chromium 与 Firefox 分别执行以下操作。

1. 以匿名身份兑换 cookie 模式的分享，核对[凭据属性](SECURITY.md#兑换链接)。查询根和子项，用普通链接下载并比较文件字节，确认其他分享路径收不到该 Cookie。
2. 登录后再下载，确认账户与分享 Cookie 可以同时发送。发送一个 Range 请求，核对 206、Content-Range 和返回字节。
3. 用同源图片、音频或视频元素打开预览，检查原生请求的 Cookie 和响应安全头。拖动播放位置并核对 Range。关闭播放器时移除 src 并调用 `load()`，观察并发占用最终回落。若只剩一个名额，拖动期间新旧请求短暂重叠可能触发 429 或 503。
4. 用仍有效的分享资格保存副本，检查同源保护头和逐项结果。确认保存与预览没有增加分享下载次数。
5. 撤销分享，再请求同一内容地址和范围，确认新的附件和预览请求得到 404，已保存的副本仍可读取。检查代理与服务日志，确保没有令牌、密码或 Cookie 值。

在两个浏览器中用同一账户分别登录，核对两端的列表和各自的 current。保留一端并退出其他登录后，另一端请求受保护接口应得到 401，查询服务器能力仍可得到 200。若已打开分享页面，还要检查页面是否提示账户凭据失效。重新登录后再验证切换账户和会话满额时的提示。

真实浏览器操作独立于模块 CTest。排查重启后意外的 404 时，先检查是否重新兑换、链接有效期和宿主时钟。当前时间早于分享创建时刻也会拒绝访问。
