# 凭据与同源保护

HTTP 入口要先确认请求从哪里来，再决定它使用哪种凭据。这样，浏览器自动附带的 Cookie 不会绕过来源检查，反向代理也不会把所有用户的限流来源混成同一个地址。本文说明 [BrowserSecurity](BrowserSecurity.cc)、[RequestCredentials](RequestCredentials.cc) 和登录响应的配合；模块装配见 [README](README.md)。

## 配置可信入口

HttpApi 构造时复制所需配置并检查组合，非法值抛出固定消息的 `invalid_argument`，不会降级为不安全模式。监听地址只允许 `127.0.0.1` 或 `::1`。

| 模式 | 必要配置 | 请求来源 |
| --- | --- | --- |
| 本机开发 HTTP | `developmentHttp=true`，关闭 Cookie 会话，Origin 和代理列表为空 | 使用 socket peer；转发身份头不能覆盖它 |
| HTTPS 同机反代 | `developmentHttp=false`，规范 HTTPS publicOrigin，1～2 个不同的精确 loopback 代理地址 | peer 必须在代理列表中，再使用经过校验的转发 IP |

正式配置即使只供 Bearer 客户端使用，也要求 Origin 和可信代理；只有 `webEnabled=true` 才允许 Cookie。`publicOrigin` 使用 [PublicOrigin](../../domain/identity/PublicOrigin.h) 规则：最多 256 字节，DNS 小写、默认 443 端口省略、IPv6 带方括号，不含 userinfo、路径、尾部斜线、query 或 fragment。配置值本身必须已经规范化。部署文件和 TLS 设置见[部署说明](../../../deploy/README.md#配置-anof)。

正式请求的 `Host` 必须精确等于配置的 authority，也就是域名或地址及必要端口。可信 peer 必须提供唯一的 `X-Forwarded-For`（无端口、无列表、规范 IP）和 `X-Forwarded-Proto: https`。缺失或非规范转发信息返回 400；非可信 peer 带转发信息也返回 400，不带则正式入口返回 403 `REQUEST_ORIGIN_REJECTED`。`Forwarded`、`X-Real-IP` 和其余 `X-Forwarded-*` 一律拒绝。来源不能从客户端正文或 Host 推导。

这些检查也作用于健康路由；健康请求不需要业务身份，但正式模式仍需经过配置的代理。有效来源作为自有 `AuthenticationSource` 传给登录、注册、改密及单项和批量注销命令，供 runtime 限流。缺失或无法解析的连接 peer 属于入口内部错误，不使用默认地址替代。

## 登录来源

登录使用上表核实的 IP。会话记录保留登录时的地址，后续切换网络不会更新它。IPv4 和映射到 IPv6 的 IPv4 地址显示为点分十进制，其他地址用压缩 IPv6 表示，不附带端口或区域。

[登录解析器](IdentityRequest.cc) 分别确定客户端名称和平台。两项均由客户端提供线索，只用于展示，不能作为身份或设备证明。

- 显式 `client_name` 优先。缺省时按 Edge（Edg/、EdgA/、EdgiOS/）、Opera（OPR/）、Chrome（Chrome/、CriOS/）、Firefox（Firefox/、FxiOS/）、Safari（同时有 Version/ 和 Safari/）的顺序匹配 `User-Agent`，只保存首个命中的固定名称。
- 平台独立按 Android、iPhone/iPad/iPod、Windows、Macintosh、Linux 的顺序匹配，依次输出 `android`、`ios`、`windows`、`macos`、`linux`。
- 头部缺失、重复或超过 512 字节时不用它推断任何字段。未识别的字段为 null，合法显式名称仍保留。原始 User-Agent 不进入登录命令和请求日志。

本人可以在[会话列表](WIRE.md#管理本人登录)查看有效登录。管理员只能通过[安全记录](WIRE.md#安全记录与管理审计)查看成员的历史来源，不能列出其当前会话。注销后历史登录仍保留凭据模式，三个来源字段均为 null。管理审计不返回登录来源。

## 解析凭据

Cookie 解析先处理头部歧义，再提取会话值。只允许一个 Cookie 头，总值最多 8192 字节、最多 64 个 `name=value` 对；按分号分隔，允许对两端的空格和制表符。名称须符合 HTTP token 字符规则，拒绝控制字节、值内部空白、任意重复名称和不完整的键值对。框架的头部限制可能更早以 431 拒绝。

只有大小写精确的 `__Host-anof_session` 表示会话。账户凭据解析忽略其他合法 Cookie。访客路由还会单独解析分享 Cookie。会话值必须原样为规范 43 字节 base64url；不去引号、不做百分号解码，空值或非规范值返回 401。

| 请求中的凭据 | 业务入口的处理 |
| --- | --- |
| 唯一 Authorization，无会话 Cookie | 按 Bearer 解析；缺少 token、非法格式或摘要失败返回相应错误 |
| 唯一规范会话 Cookie，无 Authorization | 在 Cookie 模式启用且来源检查通过后，使用 Cookie 模式 |
| Authorization 与会话 Cookie 同时存在 | 400 `INVALID_ARGUMENT`，即使其中一个值无效也不选择优先身份 |
| 重复 Authorization 或 Cookie 语法歧义 | 400 `INVALID_ARGUMENT` |
| 两者皆无 | 受保护路由返回 401；健康、服务器能力查询、注册、登录、分享兑换和访客读取不要求已有账户会话 |

Bearer 方案名比较不区分 ASCII 大小写；分隔方案和 token 的位置要求空格，token 内不能含空白或逗号。需要账户认证时，两模式均通过 `SessionTokenCodec.digestBearer` 对裸 token 做规范解码和摘要。返回的 `RequestCredentials` 包含 digest 与独立的模式；业务请求把二者放入 `RequestContext`。真正的会话有效期、撤销、用户状态及 digest＋mode 匹配由应用和 repository 验证，不能因为 transport 解码成功就认为已授权。

Cookie 解析器返回的视图仅供同步调用。选择器结束前把必要内容转换为自有类型，异步状态不借用原始头或正文。账户凭据只传摘要和模式，分享命令持有本次授权所需的令牌值。

## Origin 和请求确认头

这里把 GET、HEAD 视为安全方法，其他方法均需考虑跨站写入。对所有非安全 Cookie 请求，以及任何携带 `Origin` 或 `X-ANOF-Request` 的非安全请求，入口要求：

1. 唯一 Origin 按 PublicOrigin 规则解析并规范化后，与配置的 Origin 相等。
2. 唯一 `X-ANOF-Request` 去掉两端空格／制表符后，值恰为 `1`。

缺少或错误 Origin 返回 403 `REQUEST_ORIGIN_REJECTED`；Origin 已通过但确认头缺少或值错误，返回 403 `CSRF_REQUIRED`。重复头或多值歧义返回 400。未启用的 Cookie 业务模式返回 403 `COOKIE_MODE_DISABLED`。GET／HEAD 可省略 Origin，以支持原生预览和下载；若提供仍须匹配。模块不开放跨域 CORS 或自动 OPTIONS。

`BrowserSecurity` 先检查 Cookie／头部歧义和来源，再执行 Origin／CSRF 检查；通过后才进入 HTTP 容量、路由和业务凭据处理。来源或语法错误因此可能先于 401、404、405 或业务条件错误返回。安全预检不查询数据库，也不替代随后由应用执行的授权。

## 公开查询的凭据检查

[服务器能力](WIRE.md#服务器能力)可匿名读取。建议不发送凭据。若浏览器自动携带会话 Cookie，或客户端提供 Bearer，[validateOptionalCredentials](RequestCredentials.cc) 只验证唯一性和编码，不计算摘要，也不查询会话状态。即使该会话已经失效，成功响应也与匿名请求相同。客户端应通过受保护的接口确认登录状态。

重复或混合账户凭据返回 400，单个凭据格式错误返回 401。Host、可信代理、Origin 与 Cookie 开关检查仍然生效。GET 可省略 Origin，提供时必须同源。未启用 Cookie 模式时使用账户 Cookie 返回 403，即使只查询公开能力。

## 登录与注册

登录正文必须含 `credential_mode`，值为 `bearer` 或 `cookie`。注册同字段可省略，默认为 bearer；注册成功只返回用户资料，不签发 Session。两者都拒绝任何 Authorization。Bearer 匿名请求遇到会话 Cookie 返回 400，Cookie 登录／注册则必须先通过同源保护。

Cookie 模式可以携带旧会话，但仍检查 token 编码。非规范旧值返回 401，不发清除头。规范但已过期、撤销或数据库中不存在的旧值，不作为身份验证，也不妨碍用密码重新登录；该请求不会因此撤销其他 Session。模式位于正文中，匿名入口只有收齐并解析合法正文后才能完成这一模式检查。

Bearer 登录成功 JSON 保留 `user`、`expires_at`、`token_type`、`access_token`。Cookie 登录成功 JSON 只有 `user`、`expires_at`、`credential_mode="cookie"`，秘密通过响应头交付：

```text
Set-Cookie: __Host-anof_session=<新会话值>; Path=/; Secure; HttpOnly; SameSite=Strict; Max-Age=172799
```

示例假设签发期限为两天，生成响应时已过去半秒。`<新会话值>` 是占位符，Cookie 没有 Domain。[登录响应](IdentityResponse.cc) 使用 [LoginResult::remainingSeconds](../../application/identity/IdentityCommands.h) 计算从响应生成时刻到 `expires_at` 的剩余整秒，不足一秒或已到期取 0。服务端在到期时刻即拒绝凭据。后续请求不会续期，重启修改期限也不会重算已有登录。

登录、邀请创建和回看在转换时先序列化非秘密字段，再把秘密直接加入最终正文或头部，不进入通用 JSON DOM、日志、异常或 URL。响应缓冲的清理范围见[生命周期说明](STREAMS.md#收体与秘密缓冲)。

登录时，找不到账户仍执行占位验密，禁用账户也要验证密码。验密后，应用按原用户 ID 复核密码版本、认证 epoch、用户 revision 和启用状态。密码错误、账户已注销或任一复核项变化都返回 `INVALID_CREDENTIALS`。只有密码正确且两次读取的账户状态一致时，登录者才能通过 `ACCOUNT_DISABLED` 确认账户已禁用。判定顺序见[登录策略](../../domain/identity/LoginPolicy.h)。

`login_failed` 只采样已有且启用账户的密码错误。每个进程对同一账户和来源 IP 在 60 秒内最多接纳一次，写入还受全局容量和身份复核限制。记录可能延迟或缺失，不能据此统计总尝试次数。不存在的账户、禁用账户、入口限流和会话满额都不会产生这类记录。

失败登录保留浏览器中的旧 Cookie。受保护接口仍会独立校验会话，失效时返回 `UNAUTHENTICATED`。管理员重新启用账户后，禁用前已撤销的会话仍然失效，成员需要重新登录。

管理员凭有效会话即可按 ID 回看一个未删除的邀请码，无需再次验密。回看会记录审计，Cookie 请求必须通过同源及 CSRF 检查。删除和批量删除使用相同保护。原码只出现在创建或回看成功的正文中，列表、错误和批量回执都不含原码。见[登录与邀请](WIRE.md#登录与邀请)。

## 管理其他登录的写保护

[会话列表与撤销](WIRE.md#管理本人登录)都需要唯一的账户凭据。分享 Cookie 或 `X-ANOF-Share` 不能替代它。GET 列表与 POST 登录虽共用路径，只有 POST 走匿名登录检查。

用 Cookie 撤销指定登录或退出其他登录时，必须同时发送同源 Origin 和确认头。以下是浏览器保留本次登录的请求，成功返回 204，无正文和 Set-Cookie。

```http
POST /api/v1/auth/sessions/revoke-others HTTP/1.1
Host: drive.example
Origin: https://drive.example
X-ANOF-Request: 1
Cookie: __Host-anof_session=<当前会话值>
Content-Length: 0
```

仅用 Bearer 可省略两项来源保护头。若发送任一项，仍须成对通过检查。撤销成功后，目标凭据用于新请求会收到 401。即使分享资格仍有效，也不能把失效的账户凭据静默降级为匿名访问。

## 哪些响应清除 Cookie

账户 Cookie 的清除策略绑定到每次请求的响应头，使用同名空值及相同安全属性，另设 `Max-Age=0` 和 `Expires=Thu, 01 Jan 1970 00:00:00 GMT`。清除旧 Cookie 与事务是否成功是两个不同结果。

| 情况 | 行为 |
| --- | --- |
| 查询服务器能力、列出登录、指定撤销、退出其他登录、读取安全记录、管理审计和存储统计 | 成功和失败均不设置或清除 Cookie |
| Cookie 退出当前登录／改密已通过安全检查且会话值格式合法 | 对可构造的最终响应清除，包括成功、401、业务拒绝、提交未知、过载、ready 拒绝和选择器后的框架超时／正文限制 |
| 无 Cookie、无 Authorization，但退出登录显式通过同源保护 | 可返回 401 并清除 |
| Cookie 登录正文与模式检查通过 | 仅成功响应设置新 Cookie，业务失败、提交未知、过载和超时都保留旧 Cookie |
| Cookie 语法、来源、Origin 或 CSRF 未通过 | 不因该请求清除 Cookie |
| 本人永久注销账户 | 仅在确认受理并返回 202 时清除 Cookie。安全拒绝、401、密码错误、条件失败、提交未知和超时均不清除 |
| 管理员单项或批量代办注销、查询进度及分页查看任务 | 保留管理员 Cookie |
| Bearer 账户认证 | 不签发或清除账户 Cookie |
| 分享兑换 | 仅 cookie 模式成功时设置对应路径的分享 Cookie，账户 Cookie 不变 |

登录在解析正文前被拒绝时也不会发送清除头。选择器之前的 HTTP 解析、头部大小或头部超时错误也没有每请求清除状态。普通 Cookie 业务 401 不额外自动清 Cookie。

所有使用账户 Cookie 的批量写入都要通过 Origin 和 CSRF 检查。批量注销整批提交一次管理员当前密码，按操作者与可信来源限流，在目标事务外验密一次。错密或限流时整批返回 403 或 429，零项受理。随后每个目标事务复核操作者会话、管理员权限和验密时的密码快照。密码不出现在回执和诊断记录中。

响应丢失时，浏览器可能仍保留旧 Cookie。对于永久注销，目标账户的会话在受理事务提交时已撤销，浏览器保留 Cookie 不会恢复访问权。管理员可用自己的会话[查询受理结果](WIRE.md#永久注销账户)。

## 列表游标认证

游标签名器是 `HttpApi` 的必需借用依赖。生产实例提供独立的内存密钥，存活到 HTTP 清理及外部任务完成；transport 不创建私钥，不接受未签名回退。游标的原始字节先认证后解析，错误响应不区分篡改、旧密钥和其他无效游标，也不记录 payload。签名器自身的运行错误返回服务错误。

[分享游标](BrowseProtocol.cc)和普通列表共用实例启动时生成的签名密钥，重启后须从首页重新查询。所有者列表从结果取得 owner，访客列表绑定分享与父节点。两者还绑定各自的查询类型、页大小和排序位置。通过验签后仍要在当前授权快照中检查身份和范围。

[事件游标](internal/ActivityProtocol.cc)与其他列表共用签名器，独立校验载荷版本和字段。HTTP 验签后将本次筛选和游标分别交给[应用](../../application/identity/ActivityService.cc)。应用先复核有效会话，检查管理权限和指定成员是否存在，再比对实例、查看者、视角、目标、关联账户、筛选和页长。即使管理员查的是自己，也不能把本人入口的游标带到成员入口。

## 管理员资源的授权顺序

[注册默认配额与管理员概况](WIRE.md#管理员资源) 均要求当前管理员身份。[管理员执行器](../../runtime/AdminResourceExecutor.cc) 处理轻量查询时，先在元数据线程通过 authorizeRuntime 验证当前管理员身份，再回到所属事件循环采样并发占用，不调用磁盘采样。响应不含原始配置或密钥路径。

配额 PUT 先通过公共来源和凭据检查，再依次检查查询参数、媒体头、`If-Match` 语法及正文。请求合法后，应用在写事务内先授权再比较实例和版本。无有效会话返回 401，普通成员返回 403，错误响应均不带当前 ETag。实际变更与审计一起提交，提交前再次核对操作者。这些管理员操作均不签发或清除 Cookie。

## 传输策略的授权对象

[上传容量查询](WIRE.md#上传登记容量) 通过 `GetMyUploadCapacity` 从会话确定账户。响应只公开本人的活动数和记录总数。实例级字段给出配置上限，其他账户及实例的实际用量保留在服务端。登记满额时，`error.details.reason` 只说明触发限制的层级。

本人并发与速率 GET 省略命令的 target。管理员路由把路径中的用户 ID 作为显式目标，即使目标就是操作者，也按管理员权限授权。策略 PUT 先通过公共来源与凭据检查，再解析策略值及 If-Match。格式正确的条件交给应用在授权后比较，避免通过 412 探测其他账户的策略。

PATCH 和已登录的预览、下载 GET 使用打开结果中已绑定授权账户的额度。同一账户换用 Bearer、Cookie 或另一个上传 ID，仍共享同方向的并发名额和账户速率预算。客户端可读取的并发和速率字段见[传输策略](WIRE.md#传输策略)。

## 分享访客凭据

### 兑换链接

页面从链接片段取得分享 ID 和长期令牌后清除片段，使用同源 HTTPS 和 no-referrer。只把长期令牌和可选密码放进兑换正文。已有的同路径分享 Cookie 不参与兑换，显式 `X-ANOF-Share` 头、重复 Cookie 名或重复字段会被拒绝。密码沿用账户密码输入规则，省略与空字符串不同。

| mode | 兑换条件与成功交付 |
| --- | --- |
| cookie | 启用浏览器模式。首次匿名兑换也要提供同源 Origin 和 `X-ANOF-Request: 1`。正文中 access_token 为 null，短期令牌通过 Set-Cookie 交付 |
| token | 正文返回 access_token，不发 Set-Cookie。携带账户 Cookie 的写请求仍须满足同源及 CSRF 检查。本地开发 HTTP 仅支持该模式 |

分享 Cookie 名为 `__Secure-anof_share`，带 Secure、HttpOnly、SameSite=Strict，无 Domain。Path 精确到 `/api/v1/shared/<share_id>`，末尾不加斜线，使根查询和子路径都能携带它。Max-Age 取剩余整秒，访问截止还受链接到期时间约束。兑换保留账户 Cookie。页面片段不会随 HTTP 请求发送。不得将分享秘密放入请求路径、查询串、跳转地址、错误正文、观测模板或日志。

兑换时只有 [ShareExchange](../../application/ports/ShareDispatcher.h) 中的 `ShareGrant` 能交付短期凭据。[分享处理器](internal/Sharing.cc) 将 `SharePasswordChallenge` 交给 [shareChallengeResponse](JsonResponse.cc)，由 `ProtocolError::SharePasswordRequired` 生成带[来源提示](WIRE.md#分享来源提示)的 403。错误密码走 `ErrorCode::SharePasswordInvalid`。不要用普通业务错误构造挑战，也不要在分享失效、密码错误或限流时复用先前的提示。

### 浏览和下载

1. 浏览器用同源地址读取分享根，再列目录或直接打开文件下载地址。同源图片、音视频预览和原生下载都无需添加自定义头。程序客户端使用 `X-ANOF-Share` 发送短期令牌。[代理示例](../../../deploy/nginx/anof.conf)转发该头及 Cookie。不要把访问令牌拼到查询串中。
2. 每次访问只接受一种分享凭据，可叠加一种账户凭据。分享头和分享 Cookie 同时出现、账户 Bearer 和会话 Cookie 同时出现都返回 400。兑换和访客读取仅在缺少账户凭据时按匿名处理，提供失效账户凭据返回 401。viewer 反映本次身份，不能在失败后自动改用匿名请求。
3. 分享凭据缺失、过期、错配或目标越界返回 404。访问会话仅保留在当前进程，重启后重新兑换。恢复备份后原链接不能继续使用。分享范围由当前节点和祖先链决定，撤销或移出范围会阻止新的 HEAD、Range 和重试。已开始传输的处理见[分享下载](STREAMS.md#分享下载)。

访问会话上限为每实例 4096 个、每分享 128 个。达到上限返回 429 `SESSION_LIMIT_REACHED`，账户登录会话满则返回 409。兑换还受全局、可信来源以及来源与分享组合的限流，触发时返回 429 `RATE_LIMITED`。错误响应不会交付短期令牌。

### 保存时如何组合凭据

[保存副本](WIRE.md#保存分享副本)需要一种账户凭据和一种短期分享凭据。登录或切换账户后，仍可使用有效期内的匿名访问资格。接收者取自本次请求的账户。保存不续期，也不签发新凭据。

| 账户 | 分享 | POST 的来源检查 |
| --- | --- | --- |
| Bearer | `X-ANOF-Share` | 可省略 Origin 和确认头。若发送其中之一，必须成对通过校验 |
| 会话 Cookie | `X-ANOF-Share` | 启用浏览器模式，同源 HTTPS Origin 和 `X-ANOF-Request: 1` 均必需 |
| Bearer | 分享 Cookie | 同上，Bearer 不能免除分享 Cookie 的写保护 |
| 会话 Cookie | 分享 Cookie | 同上 |

同一类凭据重复或混用返回 400。通过来源检查后，账户缺失或失效返回 401，有账户但缺少有效分享资格返回 404。不要用长期令牌或密码代替短期凭据。

### 原生预览的安全边界

普通文件使用账户 Cookie，分享文件使用路径匹配的分享 Cookie，并可携带账户 Cookie。直接将同源预览 URL 交给图片或媒体元素，不能在 URL 附加令牌。页面的 `media-src` 应允许同源媒体。代理还需保留[预览响应](WIRE.md#在线预览)自己的沙箱策略、nosniff 和禁止缓存的响应头。文本只显示源码，不能作为 HTML 插入页面。获准预览的用户能取得原始字节，下载计数无法证明内容是否已被保存。
