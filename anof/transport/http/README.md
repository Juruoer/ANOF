# HTTP 接入层

transport 把 HTTP 请求转换为应用命令，再把异步完成结果转换为响应。它负责路由、输入格式、浏览器来源保护和网络发送；身份授权、数据库事务、密码计算与文件操作交给应用及 runtime。库目标是 `anof_http`，依赖类型化端口和 muduox 的 HTTP、router、middleware 接口，不创建工作线程。

以创建目录为例，`HttpApi` 先检查来源、凭据和内容头，再把请求交给 `CreateDirectoryHandler`。处理器收齐 JSON 后构造命令，通过任务调度端口（dispatcher）提交。runtime 在元数据线程执行用例，将结果送回 HTTP 所属的事件循环，处理器才发送 201 和新目录信息。如果等待期间请求超时，HTTP 停止发送，但已开始的事务仍可能完成。

## 从哪里开始

| 你要做的事 | 阅读入口 |
| --- | --- |
| 将 HTTP 接到服务中 | 下方装配示例、[HttpApi.h](HttpApi.h)、[runtime](../../runtime/README.md) |
| 查找请求字段、路由、条件和响应 | [HTTP 协议](WIRE.md) |
| 排查分享链接、访客授权和原生下载 | [分享接口](WIRE.md#分享管理和访客访问)、[两类凭据](SECURITY.md#分享访客凭据)、[下载与统计](STREAMS.md#分享下载) |
| 将分享保存到本人空间或在线预览文件 | [保存副本](WIRE.md#保存分享副本)、[保存凭据](SECURITY.md#保存时如何组合凭据)、[在线预览](WIRE.md#在线预览) |
| 核对上传历史删除后的查询和容量 | [上传表示与续传](WIRE.md#上传表示与续传)、[登记容量](WIRE.md#上传登记容量) |
| 调整新成员的默认配额或查看实例传输限制 | [管理员资源](WIRE.md#管理员资源)、[权限与条件](SECURITY.md#管理员资源的授权顺序) |
| 核对加密实例的续传、Range 和存储用量 | [内容加密与传输](STREAMS.md#内容加密与传输)、[上传与存储](WIRE.md#上传与存储) |
| 排查上传登记失败、并发拒绝或传输等待 | [上传登记容量](WIRE.md#上传登记容量)、[传输策略](WIRE.md#传输策略)、[字节额度](STREAMS.md#正文如何等待账户速率额度) |
| 查看登录来源、历史安全记录或管理操作 | [登录来源](SECURITY.md#登录来源)、[安全记录与管理审计](WIRE.md#安全记录与管理审计)、[查询测试](TESTING.md#安全记录与存储统计) |
| 核对文件引用、加密开销和在途上传 | [存储统计](WIRE.md#存储统计)、[实例内容预算](WIRE.md#实例内容预算) |
| 判断服务支持哪些功能或退出其他设备的登录 | [服务器能力](WIRE.md#服务器能力)、[管理本人登录](WIRE.md#管理本人登录)、[验证入口](TESTING.md#会话管理与服务器能力) |
| 排查登录失败、邀请码回看或删除 | [登录与邀请](WIRE.md#登录与邀请)、[回看与审计](STREAMS.md#回看邀请码与审计提交)、[回归测试](TESTING.md#登录失败与邀请历史) |
| 调整凭据或代理接入 | [凭据与同源保护](SECURITY.md) |
| 修改异步回调、上传或下载 | [请求与流的生命周期](STREAMS.md) |
| 选择回归测试 | [测试导航](TESTING.md) |

服务器运行、HTTPS 代理配置见[部署说明](../../../deploy/README.md)；本目录面向调用和维护 C++ 接入层的开发者。

## 接到已有服务

调用方先准备 dispatcher、token codec、请求 ID 生成器、内存中的 `ready` 回调，以及经过校验的实例配置。目录处理器与 HttpApi 应使用同一就绪状态。下面是装配片段，所有名称代表调用方已经创建的对象，在 server 所属事件循环上执行；它不是独立程序：

```cpp
CreateDirectoryHandler handler(directoryDispatcher, ready, taskObserver);
HttpApi api(codec, requestIdentity, ready, handler.stream(),
            identityDispatcher, inviteHistoryDispatcher, accountDeletionDispatcher, transferDispatcher, driveDispatcher,
            browseDispatcher, managementBatchDispatcher, driveBatchDispatcher,
            transferPolicyDispatcher, transferCapacityDispatcher, adminResourceDispatcher,
            shareDispatcher, shareActionDispatcher, historyDeletionDispatcher, overviewDispatcher,
            cursorAuthenticator, instanceConfiguration, sessionManagementDispatcher,
            activityDispatcher, serverInfo, httpObservation);
api.configure(server);
```

随后由调用方启动监听。生产服务的监听失败处理与停止顺序由 [InstanceServer](../../runtime/InstanceServer.cc) 负责。`HttpApi::configure` 只能在启动前调用一次；它安装组合选择器、响应头策略和交换观察器，并设置额外 I/O 线程数为 0。装配后不要再用其他 setter 覆盖这些策略。HttpApi 自身不启动、停止 server，也不退出事件循环。

`InstanceConfiguration` 的安全值被复制到策略中，配置对象不必随请求存活。dispatcher、游标签名器、codec、请求 ID 生成器和回调引用的其他资源则必须活过 HTTP 清理与所有外部任务的完成处理。`handler.stream()` 及 server 安装的回调不借用 handler 或 HttpApi 对象本身。

停止时先关闭新业务准入，再调用 `HttpServer::stop`。继续驱动事件循环，等待 HTTP 清理通知和外部任务完成，最后销毁依赖。如何处理运行中的事务、迟到结果和文件缓冲，见[停止与取消](STREAMS.md#停止与取消)；整个服务的 worker 退出及实例锁寿命见 [runtime 设计](../../runtime/DESIGN.md#停止顺序和锁的寿命)。

## 代码如何分工

[AdminResourceHandler](internal/AdminResourceHandler.cc) 通过 [AdminResourceDispatcher](../../application/ports/AdminResourceDispatcher.h) 读取和替换注册默认配额。[InstanceServer](../../runtime/InstanceServer.cc) 通过 `adminResourceDispatcher()` 注入 [AdminResourceExecutor](../../runtime/AdminResourceExecutor.cc)。它复用元数据队列执行授权和配额事务。传输限制由管理员概况提供。HTTP 直接编码任务返回的快照，见[管理员资源](WIRE.md#管理员资源)。

[HttpApi.cc](HttpApi.cc) 注册路由并选择处理方式。[BrowserSecurity](BrowserSecurity.h) 与 [RequestCredentials](RequestCredentials.h) 完成同步入口检查；请求格式由 `IdentityRequest`、`AccountRequest`、`DriveRequest`、`TransferRequest`、`BrowseProtocol` 和对应的 Response 文件转换。公共值和命令来自[应用端口](../../application/ports/README.md)，HTTP 类型不进入业务用例。

生产服务通过 [InstanceServer](../../runtime/InstanceServer.h) 的 `sessionManagementDispatcher()` 借用 [IdentityExecutor](../../runtime/IdentityExecutor.h)，通过 `serverInfo()` 按值传入[公开能力](../../application/ports/ServerInfo.h)。HTTP 用前者查询和撤销登录，用后者直接回答能力查询。装配时应按实际启用的功能填写能力，尤其要让 `cookieLogin` 与 `webEnabled` 一致。

[ActivityHandler](internal/ActivityHandler.cc) 通过 [ActivityDispatcher](../../application/ports/ActivityDispatcher.h) 查询安全记录、管理审计和存储统计。生产装配的 `activityDispatcher()` 与管理员资源共用执行器。事件翻页复用已有游标签名器，见[事件查询与统计](STREAMS.md#事件查询与统计)。

邀请回看只走 [InviteHistoryDispatcher](../../application/ports/InviteHistoryDispatcher.h)。单项邀请撤销由身份端口处理，批量撤销交给管理批次端口。删除邀请和上传历史共用 [HistoryDeletionDispatcher](../../application/ports/HistoryDeletionDispatcher.h)。删除后如何核对结果见[登录与邀请](WIRE.md#登录与邀请)和[上传表示与续传](WIRE.md#上传表示与续传)。

[分享入口](internal/Sharing.cc) 使用[两个分享端口](../../application/ports/ShareDispatcher.h)。生产环境将同一个 [ShareExecutor](../../runtime/ShareExecutor.h) 分别作为 `ShareDispatcher` 和 `ShareActionDispatcher` 注入。前者负责所有者管理、访客浏览和文件打开，后者负责兑换和[批量保存](internal/BatchHandler.cc)。

例如，匿名访客兑换受密码保护的链接时，可以先从[密码挑战](WIRE.md#分享来源提示)看到脱敏提示。兑换成功后即可在同源页面预览或下载。登录后，只要访问资格仍有效，就能把所选文件或目录保存到自己的私人空间。

[管理员概况](WIRE.md#管理员概况与实时刷新)和实时占用由 [OverviewDispatcher](../../application/ports/OverviewDispatcher.h) 提供。只刷新并发数时调用 runtimeUsage，避免再次获取磁盘空间。

[TransferPolicyHandler](internal/TransferPolicyHandler.cc) 通过 `TransferPolicyDispatcher` 处理上传并发和速率策略，通过 `TransferCapacityDispatcher` 查询本人上传容量、读写下载并发。[InstanceServer](../../runtime/InstanceServer.cc) 通过 `transferPolicyDispatcher()` 和 `transferCapacityDispatcher()` 将这两个端口接到同一个 [UploadExecutor](../../runtime/UploadExecutor.h)。它也负责正文传输。PATCH 和内容 GET 从已授权的打开结果取得字节额度，按 feed 或 writer 实际接纳的字节数结算。策略字段、重置和并发拒绝见[传输策略](WIRE.md#传输策略)。

账户永久注销由 [AccountDeletionHandler](internal/AccountDeletionHandler.cc) 将本人或管理员的请求提交给 [AccountDeletionDispatcher](../../application/ports/AccountDeletionDispatcher.h)。受理后，管理员可按原用户 ID 查询后台清理进度。三个入口的调用顺序及响应字段见[永久注销账户](WIRE.md#永久注销账户)。

大多数控制请求使用 [makeIdentityStream](IdentityStream.h)，由一份每请求状态负责收体、提交和发送。创建目录保留 [CreateDirectoryHandler](CreateDirectoryHandler.h) 的事务诊断接口。大块数据走 [UploadStream](UploadStream.h) 和 [DownloadStream](DownloadStream.h)，让网络与文件任务之间始终只有有限缓冲。

[RequestTrace](RequestTrace.h) 把交换与服务端请求 ID 关联，向调用方提供提交和结束事件。它只输出静态路由模板，不输出原始路径、查询、凭据或正文；观测回调必须快速返回且限制存储量。日志队列和业务审计由其他模块负责。

[BatchHandler](internal/BatchHandler.cc) 将注销任务分页及三项管理员批量写入交给 `ManagementBatchDispatcher`，将四项文件批量写入交给 `DriveBatchDispatcher`。生产实例分别用 `IdentityExecutor` 和 `DriveExecutor` 实现这两个端口，注销任务分页复用实例的游标签名器。一次批量写入提交一个命令，执行器按目标分别提交事务，HTTP 最后按输入顺序返回回执。见[生产装配](../../runtime/InstanceServer.cc)和[协议说明](WIRE.md#批量操作与注销任务分页)。

六类可排序列表和历史记录通过 [BrowseHandlers](BrowseHandlers.cc) 提交给 `BrowseDispatcher`。[BrowseProtocol](BrowseProtocol.h) 负责排序参数和签名游标，[BrowseResponse](BrowseResponse.h) 只序列化应用返回的页面和路径。签名器由实例提供，不能用默认密钥或未签名游标替代。
