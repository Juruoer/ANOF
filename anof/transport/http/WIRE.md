# HTTP 协议参考

本文用于实现调用方或修改协议转换。一次请求先经过[安全入口](SECURITY.md)，再由路由选择具体 parser 和
dispatcher；下表描述正常通过预检后的操作。应用负责身份、可见性和事务，transport
负责字段格式及线上表示。异步发送与取消见[生命周期说明](STREAMS.md)。

## 路由

下表列出健康检查、单项操作和原有集合查询，另见[管理员资源](#管理员资源)、[批量操作与注销任务分页](#批量操作与注销任务分页)和[传输策略](#传输策略)。花括号表示路径参数。健康检查、[服务器能力](#服务器能力)、注册、登录、[分享兑换和访客读取](#分享管理和访客访问)允许匿名请求。其余操作均需账户凭据，包括保存分享副本。安全检查和容量限制先于路由分派，因此错误来源请求不保证得到
404；通过这些检查后，未知路径为 404，已知路径的方法不匹配为 405 并带 Allow。只有表中显式 HEAD 可用，不自动回退 GET，也不自动处理
OPTIONS。

| 端点                                                                | 成功行为或返回表示                                                      |
|---------------------------------------------------------------------|-------------------------------------------------------------------------|
| `GET /health/live`                                                  | 返回 `{"status":"live"}`，不访问业务存储                                |
| `GET /health/ready`                                                 | ready=true 时返回 `{"status":"ready"}`，否则为 503 错误 envelope        |
| `GET /api/v1/server/info` | 200 返回 [API 主版本和服务器能力](#服务器能力) |
| `POST /api/v1/auth/register`                                        | 匿名注册，201 用户资料，不创建 Session                                  |
| `POST /api/v1/auth/sessions`                                        | 匿名登录，201 按模式返回 Bearer token 或 Set-Cookie、到期时间及用户资料 |
| `GET /api/v1/users/me/security-events` | 200 本人[安全记录](#安全记录与管理审计) |
| `GET /api/v1/admin/users/{user_id}/security-events` | 200 管理员查看指定账户的安全记录 |
| `GET /api/v1/admin/audit-events` | 200 [管理审计](#安全记录与管理审计)，可按关联账户筛选 |
| `GET /api/v1/auth/sessions` | 200 返回[本人有效登录和签发上限](#管理本人登录) |
| `DELETE /api/v1/auth/sessions/{session_id}` | 撤销本人另一条有效登录，成功 204 |
| `POST /api/v1/auth/sessions/revoke-others` | 退出其他所有登录，保留请求方，无其他登录也返回 204 |
| `DELETE /api/v1/auth/session`                                       | 登出当前 Session，成功 204                                              |
| `POST /api/v1/admin/invites`                                        | 创建邀请，201 元信息及明文 token                                  |
| `GET /api/v1/admin/invites`                                         | 未删除邀请的元信息分页，包含已撤销和失效项                                       |
| `POST /api/v1/admin/invites/{invite_id}/reveal` | 回看未删除的邀请码，200 元信息及明文 token |
| `DELETE /api/v1/admin/invites/{invite_id}/history` | 删除任意状态的邀请，204 |
| `POST /api/v1/admin/invites/{invite_id}/revoke` | 撤销并保留记录，204 |
| `GET /api/v1/users/me`                                              | 当前用户资料、instance_id 及原用户 ETag                                 |
| `PATCH /api/v1/users/me`                                            | 修改本人显示名，200 用户资料及 ETag                                     |
| `POST /api/v1/users/me/deletion` | 本人永久注销，确认受理返回 202，Cookie 模式清除本人 Cookie |
| `POST /api/v1/admin/users/{user_id}/deletion` | 管理员代办，确认受理返回 202，保留管理员会话 |
| `GET /api/v1/admin/users/{user_id}/deletion` | 管理员按原用户 ID 读取持久进度，200 |
| `POST /api/v1/users/me/password`                                    | 改密成功 204，无新 token/ETag                                           |
| `PATCH /api/v1/admin/users/{user_id}`                               | 启禁用户，200 管理用户详情及 ETag                                       |
| `GET /api/v1/admin/users`                                           | 管理用户分页，无集合 ETag                                               |
| `GET /api/v1/admin/users/{user_id}`                                 | 管理用户详情与私有空间 ID，带返回用户 ETag                              |
| `PUT /api/v1/admin/spaces/{space_id}/quota`                         | 更新空间额度 limit，200 管理额度及 ETag                                 |
| `PUT /api/v1/admin/spaces/{space_id}/contributions/{user_id}/quota` | 更新贡献额度 limit，200 管理额度及 ETag                                 |
| `GET /api/v1/admin/spaces/{space_id}/quota`                         | 空间额度，user_id 为 null，带额度 ETag                                  |
| `GET /api/v1/admin/spaces/{space_id}/contributions/{user_id}/quota` | 用户贡献额度，带绑定空间和用户的额度 ETag                               |
| `GET /api/v1/spaces`                                                | 本人私有空间和公共空间及独立额度                                        |
| `POST /api/v1/nodes`                                                | 创建目录，201 目录信息＋ETag＋Location                                  |
| `GET /api/v1/nodes/{node_id}`                                       | 活动可见节点元数据，头部/正文 ETag 一致                                 |
| `GET /api/v1/nodes/{node_id}/children`                              | 目录直接子项分页及绑定游标                                              |
| `PATCH /api/v1/nodes/{node_id}`                                     | 改名/移动或组合更新，200 NodeMetadata＋ETag                             |
| `POST /api/v1/nodes/{node_id}/copy`                                 | 文件或目录复制，201 NodeMetadata＋ETag＋node Location                       |
| `DELETE /api/v1/nodes/{node_id}`                                    | 移入回收站，200 TrashEntry＋ETag＋trash Location                        |
| `GET /api/v1/search`                                                | 按空间和字面名称查询一页活动节点                                        |
| `GET /api/v1/trash`                                                 | 按空间、可选原根 ID 查询一页回收站条目                                  |
| `GET /api/v1/trash/{trash_id}`                                      | 条目详情，200 TrashEntry＋ETag                                          |
| `POST /api/v1/trash/{trash_id}/restore`                             | 恢复，200 NodeMetadata＋ETag＋node Location                             |
| `DELETE /api/v1/trash/{trash_id}`                                   | 永久删除确认，204；不表示物理回收完成                                   |
| `GET /api/v1/users/me/upload-capacity`                              | 200 本人计数、配置阈值和期限，见[上传登记容量](#上传登记容量)            |
| `POST /api/v1/uploads`                                              | 创建/重放上传，按返回 disposition 为 201/200/202                        |
| `GET /api/v1/uploads`                                               | 上传分页或 client_upload_id 精确筛选                                    |
| `GET /api/v1/uploads/{upload_id}`                                   | 查询自有上传及保留终态                                                  |
| `HEAD /api/v1/uploads/{upload_id}`                                  | 200 仅上传头，无正文/Content-Type/Content-Length                        |
| `PATCH /api/v1/uploads/{upload_id}`                                 | 1 字节～8 MiB 原始字节，finish 确认后 204＋Upload-Offset                |
| `DELETE /api/v1/uploads/{upload_id}`                                | 逻辑取消确认 204，不代表磁盘清理完成                                    |
| `DELETE /api/v1/uploads/{upload_id}/history` | 删除终态上传历史，204 |
| `POST /api/v1/uploads/{upload_id}/complete`                         | 接纳后台校验/发布 202，已完成 200                                       |
| `GET /api/v1/nodes/{node_id}/content`                               | 授权 open 后发送完整内容/单范围，支持条件请求                           |
| `HEAD /api/v1/nodes/{node_id}/content`                              | metadataOnly open，返回完整表示头，无正文、无流式槽                     |
| `GET /api/v1/nodes/{node_id}/preview` | [在线预览](#在线预览)，支持条件请求和单范围 |
| `HEAD /api/v1/nodes/{node_id}/preview` | 识别预览类型并返回表示头，无正文 |
| `GET /api/v1/admin/storage/statistics` | 200 [存储统计](#存储统计)，包括文件引用、物理开销和上传进度 |
| `GET /api/v1/admin/storage`                                         | 预算、计量、独立 ETag 与磁盘采样                                        |
| `PUT /api/v1/admin/storage`                                         | 强 If-Match 条件更新预算，200                                           |

健康路由正文限额为 0，不调用凭据摘要或业务存储，但仍经过来源检查和全局容量限制。其余业务请求在未就绪时返回 503。`HEAD`
上传详情的成功头为 Upload-Offset、Upload-Length、Upload-State、Upload-Expires；错误 HEAD 保留错误表示的类型与长度，但不发正文。

## 公共输入和表示

JSON 请求的媒体类型为 `application/json`，允许一个 UTF-8 charset 参数；Content-Encoding 只能缺省或为 identity。重复歧义内容头返回
400，不支持的媒体类型／编码返回 415。JSON 正文最多 65536 字节，未知字段、解码后重复键、错误类型、尾随 JSON 值和非法 Unicode
都被拒绝。解析使用 SAX，即逐项消费 JSON 事件；平坦命令不接受嵌套容器，额度更新使用专用两层解析器。

无正文业务请求在头部检查中拒绝非零 Content-Length、Transfer-Encoding 和 trailer，并在完整输入时再次检查。已知正文长度超路由限额可由框架更早返回非
JSON 的 413。创建目录和健康入口当前未单独校验 query；调用方应只使用表中的路径。其余不提供查询功能的业务入口拒绝查询参数，列表和搜索只接受下文列出的字段。

输出 ID 使用规范小写 UUID；涉及 64 位数量和 revision 的字段通常使用规范十进制字符串，避免客户端丢失整数精度。邀请次数和上传的
`max_patch_bytes` 是 JSON 整数。时间输出为 UTC 六位微秒，支持公历 0001～9999 年；时间解析不接受省略小数、其他时区或无效日期。输入
ID 的具体严格度由各 parser 决定，条件标签、上传 ID 和游标要求非 nil、规范小写值。

模块生成的 JSON 带 `Content-Type: application/json`、`Cache-Control: no-store` 和服务端 `X-Request-ID`；401 另带 Bearer
challenge。普通错误形状如下，ID 仅为格式示例：

```json
{
  "error": {
    "code": "INVALID_ARGUMENT",
    "message": "Invalid request",
    "request_id": "40000000-0000-4000-8000-000000000001",
    "details": {}
  }
}
```

错误不回显秘密。`details` 按场景提供有限信息，包括授权后 PATCH 偏移冲突的 `offset`、[上传登记受限](#上传登记容量)的 `reason` 和[分享密码挑战](#分享来源提示)的 `sharer_masked_name`。框架错误、HEAD 与连接中止不保证
JSON；客户端不能无条件解析正文。204 无正文和 Content-Type，仍保留缓存与请求关联头。

分页和身份类 JSON 响应的公共上限为 512 KiB。注销任务页另限 128 KiB，批量回执限 64 KiB。发送器按块发送。`JsonResponse` 将正文与头分开保存，不自行指定
Content-Length 或 Transfer-Encoding，由缓冲响应或流式发送器处理定界。转换器校验结果形状失败只表示不能生成正常响应，不能据此推断应用事务已回滚。

## 身份、账户和条件写入

[IdentityRequest](IdentityRequest.cc) 解析身份命令，[AccountRequest](AccountRequest.cc) 解析账户修改。字段含义和类型如下：

| 操作           | 正文字段                                                                                                         |
|----------------|------------------------------------------------------------------------------------------------------------------|
| 注册           | 必填 login、display_name、password、invite_token；可选 credential_mode，默认 bearer                              |
| 登录           | 必填 login、password、credential_mode，模式为 bearer 或 cookie。可选 `client_name`                                                   |
| 创建邀请       | max_uses 可省略，默认 1、范围 1～10000；valid_for_seconds 默认 604800、范围 1～2592000；空对象合法，空正文不合法 |
| 本人改名       | 仅 display_name 字符串                                                                                           |
| 本人改密       | current_password 和 new_password 字符串                                                                          |
| 管理员启禁用户 | 仅 enabled 布尔值                                                                                                |
| 更新额度       | limit 对象，必需 bytes、nodes 两个规范十进制字符串，范围 0～INT64_MAX                                            |

登录名按领域规则转 ASCII 小写。密码不 trim 或归一化；显示名为 1～128 UTF-8 字节，密码输入统一要求 8～64 ASCII 字节，允许字母、数字及
`.:@$!%*#_-~?&^`，不要求字符类别组合，由领域输入类型校验。匿名请求的旧
Cookie、模式选择和秘密交付规则集中在[安全说明](SECURITY.md#登录与注册)。

五个账户写操作都要求唯一强 If-Match，支持以下三种标签形状：

```text
"user-<user_id>-<revision>"
"quota-space-<space_id>-<revision>"
"quota-contribution-<space_id>-<user_id>-<revision>"
```

只去除头值外围空格／制表符，revision 为 1～INT64_MAX 的规范十进制。缺失返回 428，重复、弱标签、列表、通配符、空值或畸形标签返回
400。合法但种类、ID 或版本不匹配的标签仍传给应用，应用先鉴权再判定 412，HTTP 不提前比较当前资源。登录、注册、邀请创建和创建目录不增加这一条件要求。

[IdentityResponse](IdentityResponse.cc) 的 UserProfile 包含
id、login、display_name、role、enabled、revision、created_at、updated_at，不暴露 auth epoch、密码版本或摘要。只有 GET me 的
CurrentUserView 额外输出 instance_id，保持原用户 ETag；登录、注册和改名的用户形状不因此改变。管理用户形状为
`{user,private_space_id}`，管理额度形状为 `{space_id,user_id,quota}`，空间额度的 user_id 为 null。

用户和额度 ETag 来自返回资源的 revision；列表不生成单资源 ETag。元数据 JSON GET 不实现条件缓存，If-None-Match 不使其返回
304。改密成功为 204，不返回新 token 或 ETag。旧密码不正确、最终 Session 失效和条件变化分别由应用返回 403、401、412。

## 服务器能力

客户端连接时可匿名发送 `GET /api/v1/server/info`，省略查询、正文和凭据。成功返回 200、`Cache-Control: no-store` 和服务端 `X-Request-ID`。下面是关闭 Cookie 登录的实例示例。

```json
{
  "api_version": "v1",
  "capabilities": {
    "sharing": true,
    "share_save": true,
    "preview": true,
    "preview_utf16": true,
    "preview_quicktime": true,
    "session_management": true,
    "cookie_login": false,
    "security_events": true,
    "admin_audit_events": true,
    "storage_statistics": true
  }
}
```

`api_version` 表示 HTTP API 主版本。能力只描述服务提供的功能，具体操作仍需鉴权。响应不包含程序版本、实例 ID、用户资料或原始配置。携带一个格式正确的账户凭据得到相同结果，即使该登录已到期或撤销。详见[公开查询的凭据检查](SECURITY.md#公开查询的凭据检查)。

`security_events` 对应本人和管理员指定账户的安全记录，`admin_audit_events` 对应管理审计，`storage_statistics` 对应详细存储统计。

客户端忽略未知键，缺失或为 false 的功能不启用。例如未声明 `session_management` 时隐藏会话管理入口。旧服务返回 404 时仍可使用已知基础操作。401 或 403 应先检查凭据与来源，超时或 5xx 表示本次查询失败，避免将其缓存为永久缺少某项能力。

## 管理本人登录

同一条 `/api/v1/auth/sessions` 路径上，POST 用于[登录](#登录与邀请)，GET 要求已有账户凭据。列表、指定撤销和退出其他登录均不接受查询、正文或尾部字段。使用 Cookie 撤销时须通过[同源与 CSRF 检查](SECURITY.md#管理其他登录的写保护)。成功响应带 `Cache-Control: no-store` 和 `X-Request-ID`。三项操作成功或失败都不改变 Cookie。

例如，用 Bearer 发送 `GET /api/v1/auth/sessions`，可能得到以下 200 响应。这里的实例刚把签发上限调为 1，已有两条有效登录。

```json
{
  "max_active_sessions": 1,
  "items": [
    {
      "session_id": "40000000-0000-4000-8000-000000000001",
      "credential_mode": "cookie",
      "created_at": "2027-01-02T09:00:00.000000Z",
      "expires_at": "2027-01-09T09:00:00.000000Z",
      "source_ip": "2001:db8::1",
      "client_name": null,
      "platform": null,
      "current": false
    },
    {
      "session_id": "50000000-0000-4000-8000-000000000001",
      "credential_mode": "bearer",
      "created_at": "2027-01-01T09:00:00.000000Z",
      "expires_at": "2027-01-08T09:00:00.000000Z",
      "source_ip": "192.0.2.1",
      "client_name": "Desktop",
      "platform": "linux",
      "current": true
    }
  ]
}
```

每项都含登录时的 `source_ip`、`client_name` 和 `platform`。地址必有值，名称和平台可以各自为 null。客户端名称可能由用户填写，不能用来判断哪一项是当前登录。见[登录来源](SECURITY.md#登录来源)。

列表一次返回 1～128 条有效账户登录，按创建时间降序排列，同一微秒按小写 ID 升序排列。只有请求方的 `current` 为 true。同一设备可有多条登录，分享访问资格不计入列表。公开的 `session_id` 只能用来指认目标，无法用于登录。

- 用示例中的 Bearer 发送 `DELETE /api/v1/auth/sessions/40000000-0000-4000-8000-000000000001` 可撤销第一项。目标接受大小写十六进制非零 UUID。格式错误或指定当前项返回 400 `INVALID_ARGUMENT`。他人、未知、已撤销或过期的目标统一返回 404 `NOT_FOUND`。请求方登录失效返回 401 `UNAUTHENTICATED`。
- 只保留当前登录时，发送 `POST /api/v1/auth/sessions/revoke-others`，不要发送 `{}`。撤销范围以写事务中可见的有效登录为准，事务之后的新登录保留。两种撤销成功均返回 204，无正文。退出当前登录使用单数路径 `DELETE /api/v1/auth/session`，见 [Cookie 清除规则](SECURITY.md#哪些响应清除-cookie)。
- 收到 500 `COMMIT_OUTCOME_UNKNOWN` 或丢失回执后重新查询列表。避免自动重放退出其他登录，以免撤掉稍后新登录的设备。限流、队列不可用和元数据存储已满分别为 429、503 和 507。

[会话配置](../../../deploy/config.toml)中的 `sessions.lifetime_days` 默认 7 天，范围 1～365。`sessions.max_active_per_user` 默认 32，范围 1～128。Cookie 与 Bearer 共用名额。重启后新期限只影响新登录，调低上限保留旧登录。占用达到或超过上限时，新登录返回 409 `SESSION_LIMIT_REACHED`。可从仍有效的登录退出其他会话，必要时再退出当前会话。若手边没有有效凭据，可等待到期，或请部署者在硬上限内临时提高上限并重启，登录清理后再恢复配置。

## 安全记录与管理审计

下列 GET 请求省略 `/api/v1` 前缀。请使用单一有效账户凭据，不发送正文。成功返回 200、`Cache-Control: no-store` 和 `X-Request-ID`。

| 请求示例 | 可见范围 |
| --- | --- |
| `/users/me/security-events?category=session&limit=20` | 只看本人。分类可选 `account`、`session`、`quota`、`transfer` |
| `/admin/users/40000000-0000-4000-8000-000000000001/security-events?type=login_failed` | 管理员查看指定成员，字段与本人入口相同。禁用、注销中及已注销的账户仍可按原 ID 查询，未知目标返回 404 |
| `/admin/audit-events?category=invitation` | 管理员查看管理操作。分类可选 `account`、`invitation`、`quota`、`transfer`、`maintenance`。仅此入口接受 `user_id`，匹配操作者或目标，无匹配时返回空页 |

例如，第一项查询只有一条登录失败记录时，响应如下。失败记录采用[有限采样](SECURITY.md#登录与注册)。

```json
{
  "items": [{
    "event_id": "1-7",
    "occurred_at": "2027-01-01T00:00:00.000000Z",
    "category": "session",
    "type": "login_failed",
    "details": {
      "credential_mode": "bearer",
      "source_ip": "192.0.2.1",
      "client_name": "Desktop",
      "platform": "linux"
    }
  }],
  "next_cursor": null
}
```

例如，管理员查询 `GET /api/v1/admin/audit-events?category=account&type=user_registered` 时，注册人尚无已认证的操作者 ID。响应中的 `subject_id` 指向注册成功的账户。

```json
{
  "items": [{
    "event_id": "1-6",
    "occurred_at": "2026-12-31T23:59:00.000000Z",
    "category": "account",
    "type": "user_registered",
    "actor": "registration",
    "actor_id": null,
    "subject_id": "40000000-0000-4000-8000-000000000001",
    "details": {"invite_id": "50000000-0000-4000-8000-000000000002"}
  }],
  "next_cursor": null
}
```

管理审计另有 `actor`（user、registration、local_operator 或 system）、`actor_id` 和 `subject_id`，后两个键无对应账户时为 null。个人注册的 `details` 为 `{}`，管理侧注册和邀请操作可见 `invite_id`。撤销数量 `count` 为整数。设置变化用 `before` 和 `after`，计量值是十进制字符串，例如上传并发恢复继承为 `{"before":"3","after":null}`。速率的 `"0"` 表示不限速。维护事件只返回 `outcome`。各类型和详情见 [OpenAPI](../../../api/openapi.yaml) 的 SecurityEvent 和 AdminAuditEvent。

### 筛选与续页

- `category` 和 `type` 区分大小写，必须属于当前视角且相互匹配。`from` 含起点，`to` 不含终点，采用示例中的六位微秒 UTC 格式，同时提供时要求 `from < to`。每页按当时的 `audit_retention_days` 过滤，默认保留 90 天。
- `limit` 默认 50，范围 1～200。按时间降序排列，同一微秒按来源编号升序、来源内序号降序排列。`event_id` 由来源编号和序号组成，只在同一实例历史内标识事件，不能当作游标。
- 将非空 `next_cursor` 原样作为下次的 `cursor`，保持入口、账户、目标、筛选和页长一致。末页为 null。每页重新鉴权，新增记录可能需要刷新首页才能看到，过期记录可能消失。服务重启后从首页重新查询。
- 未知、重复或空参数、超过 2048 字节或失效的游标返回 400 `INVALID_ARGUMENT`。凭据失效返回 401，权限不足返回 403。查询受限时见[错误分类](#错误分类)。

## 登录与邀请

登录请求可在三个必填字段外添加 `"client_name":"Desktop"`。名称须为 1～64 个 UTF-8 字节，保留首尾空格，不截断。空串、null、控制字符以及正文自报的 `source_ip` 或 `platform` 均返回 400 `INVALID_ARGUMENT`。省略名称时按[登录来源](SECURITY.md#登录来源)规则识别。登录成功响应不回显来源，查看当前设备请查询[本人登录](#管理本人登录)。

登录失败时按 `error.code` 判断原因。两种凭据模式使用相同的业务码，失败时保留旧 Cookie。

| 状态和错误码 | 含义 |
| --- | --- |
| 401 `INVALID_CREDENTIALS` | 登录名不存在、已受理注销、密码错误或验密期间身份发生变化 |
| 403 `ACCOUNT_DISABLED` | 密码正确且最终复核仍为同一禁用账户 |
| 401 `UNAUTHENTICATED` | 旧会话 Cookie 编码不合法或受保护接口的凭据无效 |
| 409 `SESSION_LIMIT_REACHED`、429 `RATE_LIMITED` | 活跃会话已满或触发请求限流 |

管理员从 `GET /api/v1/admin/invites` 取得目标 ID，再向 `POST /api/v1/admin/invites/{invite_id}/reveal` 提交空对象 `{}`。回看要求 JSON，拒绝查询参数与请求级 If-Match。回看成功返回 200，正文包含与创建时相同的原码 `token` 和当前的 `invite` 元信息。列表只提供元信息。创建回执丢失时，先核对目标记录，避免重复创建。

回看不会消耗次数、延长有效期或恢复注册资格。若回看收到 500 `COMMIT_OUTCOME_UNKNOWN`，可由管理员再次主动查看，每次成功查看都会单独记入审计。处理流程见[回看邀请码与审计提交](STREAMS.md#回看邀请码与审计提交)。

单项撤销和删除均不发送正文、查询参数或 If-Match。撤销后仍能回看，重复撤销仍在册的邀请返回 204。删除同时终止注册资格，已注册成员不受影响。已删除或未知 ID 返回 404。列表游标的 `as_of` 固定过期判断时间，续页排除已删除的邀请。

## 分享管理和访客访问

以下路径省略 `/api/v1`。所有者只能分享本人私人空间内的活动文件或非根目录。管理员也不能代他人回看。路径参数使用规范小写 UUID。

| 所有者操作 | 请求与成功响应 |
| --- | --- |
| `POST /shares` | 提交 client_share_id、node_id，可选 expiration_days、password。201 返回 share 和 token |
| `GET /shares` | 按创建时间降序、ID 升序分页。按 client_share_id 精确查询时不能带 cursor 或 limit |
| `GET /shares/{share_id}` | 200 返回元信息和参考统计，不包含链接令牌 |
| `POST /shares/{share_id}/reveal` | 提交空对象 `{}`，200 返回 share 与原 token，不延长期限 |
| `POST /shares/{share_id}/revoke` | 无正文，204。终止访问，保留历史。重复撤销不改写失效原因和时间 |
| `DELETE /shares/{share_id}/history` | 无正文，204。删除仍有效的记录也会终止访问，之后查询返回 404 |

同一节点可以创建多条分享。每次独立创建使用新的 client_share_id。省略密码表示无密码，空字符串不合法。省略期限时使用实例默认值。创建回执丢失时先按键查询，再按 ID 回看。复用在册的键返回 409 `SHARE_KEY_CONFLICT`，活动名额已满返回 409 `SHARE_LIMIT_REACHED`。批量操作见[批量回执](#批量操作与注销任务分页)。

历史中的 name、kind 是创建快照，访客读取当前节点。state 可为 active、revoked、expired 或 restored。自然到期的 invalidated_at 为 expires_at。备份恢复后，原先有效的分享变为 restored，旧链接和旧会话不能使用。link_available 为 false 时回看返回 404。回看失效链接不会恢复访问。access_count 和 download_count 是十进制字符串，计数时机见[分享下载](STREAMS.md#分享下载)。

| 访客操作 | 请求与成功响应 |
| --- | --- |
| `POST /shared/{share_id}/access` | 提交 token、mode 和可选 password。200 返回 viewer、root、sharer_masked_name、expires_at、access_token，交付方式见[访客凭据](SECURITY.md#分享访客凭据) |
| `GET /shared/{share_id}` | 200 返回本次请求的 viewer、root、sharer_masked_name 和 expires_at |
| `GET /shared/{share_id}/nodes/{node_id}/children` | 按名称 UTF-8 字节、ID 升序分页，只列直接子项 |
| `GET /shared/{share_id}/nodes/{node_id}/content` | 读取文件，支持[条件和范围请求](#内容下载与条件请求) |
| `HEAD /shared/{share_id}/nodes/{node_id}/content` | 查询文件表示头，无正文 |
| `GET /shared/{share_id}/nodes/{node_id}/preview` | [在线预览](#在线预览)，每次打开重新检查访问范围 |
| `HEAD /shared/{share_id}/nodes/{node_id}/preview` | 识别预览类型，无正文 |
| `POST /shared/{share_id}/save` | 同时验证账户与分享资格，返回[逐项保存回执](#保存分享副本) |

根节点与子项只提供 id、name、kind、size。文件 size 是原文字节数的十进制字符串，目录为 null。分享列表和访客子项均返回 items 与 next_cursor，默认 100 项，limit 范围 1～200。游标不可跨集合、所有者、分享、父节点或页大小使用。

### 分享来源提示

兑换成功和查询分享根时，顶层 `sharer_masked_name` 取本次授权快照中分享创建者的当前显示名。`viewer` 表示本次访问者。[脱敏名称](../../domain/sharing/MaskedSharerName.h)通常保留首个 Unicode 标量，再加三个 ASCII 星号。例如 `😀测试` 显示为 `😀***`。首字符为空白、不可见字符或组合标记时显示为 `****`。单字显示名会露出该字，提示不能用于确认身份。

有效链接需要密码而请求未提供时，返回 403 `SHARE_PASSWORD_REQUIRED`。此时来源只在 `error.details.sharer_masked_name`，没有节点、令牌或新 Cookie。提供错误密码返回 403 `SHARE_PASSWORD_INVALID`，无密码链接收到密码返回 400。失效链接、访问资格不匹配和越界目标统一返回 404。除密码挑战外，错误响应均不提供来源提示。

### 保存分享副本

向 `POST /api/v1/shared/{share_id}/save` 同时提交[账户和短期分享凭据](SECURITY.md#保存时如何组合凭据)。请求不接受查询参数和 `If-Match`。以下是保存一个目录或文件的 `application/json` 正文。

```json
{
  "parent_id": "1ee61c4a-e163-48dd-aacd-088ed5ab8e45",
  "items": [{"node_id": "9f92a3cc-553a-4522-a345-6095b7dbe94c"}]
}
```

只允许示例中的字段。ID 必须是小写规范形式的非零 UUID。`parent_id` 指向当前账户私人空间内可写的活动目录，可以是空间根。`items` 选择 1～100 个不同的源节点。请求和回执各限 64 KiB。

- 整批预检确认访问范围，拒绝所选根互为祖先（400）或目标目录与所选目录相同或位于其子树内（409 `DIRECTORY_CYCLE`）。目录包含自身及全部活动后代，包括空目录和未翻页看到的节点。累计超过 1000 个节点返回 409 `TREE_LIMIT_EXCEEDED`。目标不可见返回 404，无权写入返回 403，目标是自己的文件返回 409 `PARENT_NOT_DIRECTORY`。
- 预检与执行共用 5 秒预算。每项独立提交，重新检查权限、范围、目标、复制后的深度上限 128 和可用额度。副本保留相对层级，使用新 ID，计入接收者的逻辑用量并占用节点名额。副本复用不可变内容，撤销原分享不会删除已保存的副本。
- 进入逐项处理后，200 的 `items` 按输入顺序返回源 `id` 和 `outcome`。仅 `SUCCEEDED` 增加新根的 `result_node_id`。其余结果增加 `code`。同名冲突或额度不足可使单项 `REJECTED`，后续项仍可执行。公共授权失效、预算耗尽或服务故障会使余项 `NOT_EXECUTED`。
- 提交无法确认时，该项为 `UNKNOWN`，后续项为 `NOT_EXECUTED`，两者的 `code` 均为 `COMMIT_OUTCOME_UNKNOWN`。保存没有幂等键。超时、丢失回执或提交未知时先只读核对目标目录，同名本身不能证明保存成功，勿自动重发。

预检阶段的完整性错误、服务暂不可用或查询超限、存储已满分别返回 500、503、507。若在逐项执行期间发生这些错误，检查 200 回执中的失败项及未执行项。代理错误和响应生成失败也可能发生在写入之后。

## 永久注销账户

普通用户先从 `GET /api/v1/users/me` 取得自己的 ETag，再向 `POST /api/v1/users/me/deletion` 提交。管理员代办时，从 `GET /api/v1/admin/users/{user_id}` 取得**目标账户**的 ETag，再向该用户的 `/deletion` 路径 POST。两个入口均将 ETag 放入 `If-Match`，以 JSON 字符串字段 `current_password` 提交**操作者自己**的当前密码。正文只允许这一个字段，沿用改密的密码和媒体类型要求。这两个写入口和按原用户 ID 单查进度的 GET 均拒绝查询参数。管理员要按状态发现任务，可使用[注销任务分页](#批量操作与注销任务分页)。

缺少条件返回 428，条件语法错误返回 400。合法条件交给应用，在鉴权和目标可见性检查后核对种类、ID 和版本。普通用户访问管理员入口、密码错误或试图注销管理员账户均返回 403。管理员可以代办已禁用的普通账户，未知目标返回 404，目标已有任务或条件已变化返回 412。

202 表示受理事务已经提交，目标账户的会话已撤销。此时后台清理仍在进行。响应固定为 `PROCESSING` / `TRANSFERS`，且 `updated_at` 等于 `accepted_at`。若 POST 响应丢失或返回 `500 COMMIT_OUTCOME_UNKNOWN`，管理员应按原用户 ID 调用 `GET /api/v1/admin/users/{user_id}/deletion` 核实结果，避免自动重发 POST。Cookie 的清除条件见[安全说明](SECURITY.md#哪些响应清除-cookie)。

管理员 GET 禁止正文，成功返回 200 和 `Cache-Control: no-store`，即使提供 `If-None-Match` 也返回当前快照。未知用户与从未受理都返回 404。202 和 200 的 JSON 均只包含 `user_id`、`state`、`phase`、`reason`、`accepted_at` 和 `updated_at`。两个时间均为 UTC 微秒时间戳。清理完成后仍可按原 ID 查询。

| state | phase | reason |
| --- | --- | --- |
| `PROCESSING` | `TRANSFERS`、`PRIVATE_TREE` 或 `FINALIZE` | `null` |
| `BLOCKED` | 当前受阻的工作阶段 | `STORAGE_UNAVAILABLE` 或 `INTEGRITY_ERROR` |
| `COMPLETED` | `DONE` | `null` |

## 节点与文件管理

创建目录要求 space_id、parent_id、name 三个字符串。名称使用领域规则，范围 1～255 UTF-8 字节，不 trim、折叠大小写或归一化。成功表示含
id、space_id、parent_id、name、kind、created_by、created_at、updated_at，Location 指向新节点，初始 ETag 为 `"node-<id>-1"`
。转换器要求有父 ID、revision 为 1 且创建／修改时间一致。

节点读取表示区分空名、无父节点的根目录，以及带 size／sha256 的文件；节点 GET 的正文 etag 与头部一致。空间列表返回按 ID
排序的私有与公共空间，并校验 owner 和贡献额度的表示形状；可见性仍由应用判断。

[DriveHandlers](DriveHandlers.cc) 与 [BrowseHandlers](BrowseHandlers.cc) 的五个文件管理写入口要求唯一强 If-Match，可解析
`"node-<id>-<revision>"` 和 `"trash-<id>-<revision>"`。格式错误与缺失沿用 400／428，五个写操作均保留合法标签的实际种类、ID 和
revision，交应用先鉴权及检查可见性，再判断条件。原路径恢复同样原样传递 DriveCondition，不在 HTTP 提前拒绝合法 NodeCondition。

| 操作           | JSON 约束                         |
|----------------|-----------------------------------|
| 改名／移动     | 至少提供 parent_id、name 之一     |
| 文件或目录复制     | 必需 space_id、parent_id、name    |
| 恢复回收站条目 | 只允许 `{}`，拒绝 parent_id、name |

这些对象拒绝未知／重复键、null 和额外嵌套。移动入回收站与永久删除不接受正文。无实际变动的修改使用应用返回的原 revision，HTTP
不自行递增版本。

复制目录时提交一次源根条件，由应用在同一事务内复制活动树（含空目录）。源根也计入 1000 个节点的上限，复制后整棵树的深度最多为 128。成功返回 201、新根的 Location 和 ETag。超限、目录环和重名返回相应错误；提交未知或丢失响应后，按新 ID 或目标父目录核对，避免自动重放。

回收站查询与移入回收站响应都输出删除时的 `original_path_segments`，最后一段等于原名称。HistoricalTrashView 和 TrashView
提供同一事务保存的路径证据，共用字段序列化；恢复使用这一历史路径，HTTP 不推测祖先。

TrashEntry 输出
id、instance_id、space_id、root_node_id、original_parent_id、name、kind、deleted_at、expires_at、revision、etag、node_count、logical_bytes。原父
ID 是历史信息，不保证该父节点仍可访问。内部删除者、成员清单和 Blob 不公开。列表每项带 etag，整页不设单资源 ETag；永久删除 204
表示逻辑操作确认，不表示物理文件已回收。

## 列表、搜索与游标

六类列表共用 sort_by、sort_order、limit 和 cursor。limit 默认 100，范围 1～200；重复、未知、不适用参数及空值均返回 400。响应为
items 与 next_cursor，末页为 null。邀请页额外返回应用提供的 as_of，后续页延续这一过期判断时间。

| 列表     | sort_by                                                          | 默认              | 其他查询参数                     |
|----------|------------------------------------------------------------------|-------------------|----------------------------------|
| children | name、kind、size、created_at、updated_at                         | name / asc        | 路由中的父目录                   |
| 搜索     | 同 children                                                      | name / asc        | 必需 space_id、q                 |
| 回收站   | name、kind、size、deleted_at、expires_at                         | deleted_at / desc | 必需 space_id，可选 root_node_id |
| 用户     | login、display_name、role、status、created_at                    | login / asc       | 无                               |
| 邀请     | status、used_count、max_uses、created_at、expires_at、revoked_at | created_at / desc | 无                               |
| 上传历史 | name、size、status、created_at、completed_at                     | created_at / desc | client_upload_id 精确核对模式    |

只指定一个排序参数时，另一个沿用列表默认值。ID 总是升序作为次级键，路径不参与排序。transport 不重新排序；应用负责授权后的查询、空值排序与查询预算。搜索
q 为 1～128 UTF-8 字节，保留 `%`、`_`、反斜杠和空格的字面意义。查询使用百分号解码。

[BrowseProtocol](BrowseProtocol.h) 使用 `base64url(payload).base64url(tag)`，两部分都要求规范、无 padding。payload 是严格
UTF-8 JSON，最多 1472 字节，完整游标最多 2048 字节，认证标签为 32 字节。签名器先验证原始
payload，成功后才解析字段；不接受未知、重复字段、旧版本或非规范十进制。编码直接保留非 ASCII UTF-8，不做全量 Unicode 转义。

上述六类排序列表使用版本 2 的游标，固定字段为
v、scope、instance_id、user_id、space_id、parent_id、root_node_id、q、sort_by、sort_order、limit、as_of、key、id。不适用字段必须为
null；as_of 和数值 key 是规范十进制字符串，v 和 limit 是 JSON
整数。签名包含实例、用户、查询条件、排序、页大小和末项位置；改变排序或页大小须重新从首页查询。应用仍在当前授权快照核对绑定，签名不是权限。

应用可以因路径预算返回少于 limit 的项。transport 核对返回的末项位置并签名应用给出的 next，最终编码超过 512 KiB
时返回服务错误，不截断字符串、不跳过行、不自行前移游标。签名器运行错误保持服务错误；失效、篡改和查询绑定不匹配为 400
INVALID_ARGUMENT。实例重启会更换签名密钥，旧游标需要重新从首页加载。

上传列表排除已删除记录。删除后按原 ID 查询返回 404，按 client_upload_id 查询返回 200 空页。client_upload_id 模式拒绝 cursor、sort_by
和 sort_order，允许有效 limit，响应仍为 items 数组和 null next_cursor。查询由只读 Browse 端口完成，不负责上传过期、取消、发布或清理。

## 管理员资源

以下操作只允许管理员使用，均拒绝查询参数。GET 不接受正文，也不返回 304。沿用[凭据与同源保护](SECURITY.md)，不改变会话 Cookie。

| 方法与路径 | 200 响应 |
| --- | --- |
| `GET /api/v1/admin/quota-defaults` | 新成员的两组注册额度和强 ETag |
| `PUT /api/v1/admin/quota-defaults` | 本次操作确认的完整额度和强 ETag |
| `GET /api/v1/admin/overview` | 管理员概况，含传输和分享限制、实时占用与存储信息 |
| `GET /api/v1/admin/runtime` | 仅刷新实时占用，不采样磁盘 |

### 注册默认配额

更新前先 GET，将返回的标签连同双引号放入唯一的 `If-Match`。PUT 正文一次提交两组完整值。下例给新成员的私有空间分配 10 GiB 和 10000 个节点，将该成员对公共空间的贡献额度设为 0 字节、1 个节点。

```json
{"private":{"bytes":"10737418240","nodes":"10000"},"contribution":{"bytes":"0","nodes":"1"}}
```

字节与节点均使用无前导零的十进制字符串，上限为 9223372036854775807。字节可为 0，表示没有可用字节。默认配额的节点至少为 1，私有空间的根目录占一个节点。更新只影响后续注册，已有成员额度、公共空间总额和实例内容预算保持不变。

条件格式为 `"qd.<instance_id>.<revision>"`，实例 ID 使用小写非 nil UUID，版本为正整数。缺失返回 428，弱标签、列表、通配符和其他格式错误返回 400。应用先授权，再比较实例和版本。条件匹配且值相同则保留原标签。实际变更会推进版本并返回新标签。离线修改用户数上限也会推进同一个设置版本。

- 返回 412 `PRECONDITION_FAILED` 时，重新 GET 并核对两组额度。即使提交值与当前值相同，过期标签也会失败。
- 返回 500 `COMMIT_OUTCOME_UNKNOWN` 时，写入可能已生效。先重新读取核对，HTTP 不自动重放。
- 配额写入存储不足返回 507 `STORAGE_FULL`，上传路径的同名错误返回 503。

### 管理员概况与实时刷新

首次加载用 `GET /api/v1/admin/overview`。users 包含 registered 与 limit，shares.active 是活动分享数，metadata_sampled_at 标记元数据采样时间。storage 和 runtime 各有自己的采样时间。quota_defaults、transfer_rate_defaults 给出当前默认值。需要修改配额、存储或默认速率时，从对应独立资源读取强 ETag，概况和实时响应都不提供条件标签。

只刷新占用时使用 `GET /api/v1/admin/runtime`，响应直接对应概况内的 runtime 对象。concurrent_uploads、concurrent_downloads 和 anonymous_downloads 是同一次采样的整数，sampled_at 是采样时间。下载总数包含正在传输的预览。匿名下载和匿名预览都计入 anonymous_downloads，该值是总数的子集。

[实例配置](../../../deploy/config.toml)的 sharing 表对应两组响应字段。已发布实例可以省略该表或其中部分设置，加载时为缺项应用默认值，保留显式设置，不回写配置文件。

| 响应位置 | 配置字段与默认值 |
| --- | --- |
| sharing_limits | default_expiration_days 为 7，max_expiration_days 为 365，share_history_retention_days 为 30，access_session_lifetime_minutes 为 120 |
| sharing_limits | max_active_shares_per_user 为 1000，max_active_shares_total 为 10000 |
| transfer_limits | max_concurrent_anonymous_downloads 为 3，max_anonymous_download_rate_kib_s 为 1024 |

### 实例传输限制

概况中的传输限制包括匿名下载限额、上传和下载的实例总速率、实例并发、账户默认并发，以及[四项登记上限和三项期限](#上传登记容量)。实例总速率以 KiB/s 为单位，0 表示不限。匿名下载速率上限必须为正数，所有匿名访客共享此额度，同时受实例下载总速率约束。账户默认并发保留配置值，即使高于实例上限也不裁剪。字段见 [OpenAPI](../../../api/openapi.yaml) 的概况响应。修改配置文件后需重启服务才会更新此快照。查询本人当前登记用量请使用 `upload-capacity`，查询或调整账户默认速率见[传输策略](#传输策略)。

## 上传与存储

创建上传要求 client_upload_id、space_id、parent_id、name、length，可选 sha256。length 是 0～1 TiB 的规范十进制字符串，sha256 为
64 位小写十六进制；ID 要求非 nil、规范小写 UUID。完成请求必须为 `{}`，或同时给出 parent_id 和 name。创建／重放的 201、200、202 由
dispatcher 的 disposition 决定；只有新建 201 设置上传 Location。完成操作的 202 表示已接纳校验／发布流程，不能据此认定文件已发布。

### 上传重名时如何继续

服务先核对保留中的创建键。新登记通过空间权限和目标路径检查后，应用按名称字节精确匹配同一目录内的活动文件和目录，再检查登记限额、磁盘余量和配额。回收站条目和未发布的上传不占名。

| 发生阶段与错误 | 客户端处理 |
| --- | --- |
| 登记返回 409 `NAME_CONFLICT` | 未创建任务或预留额度，响应无 Location 和上传 ID。可改名或换目录重新登记。 |
| 登记返回 409 `UPLOAD_KEY_CONFLICT` | 同一个 `client_upload_id` 已绑定不同的原始参数。先按键核对原任务。 |
| 完成返回 409 `NAME_CONFLICT`，或受理后任务的 `last_error` 为 `NAME_CONFLICT` | 登记未锁定名称。查询原任务，确认处于 `READY` 后向 `POST /api/v1/uploads/{upload_id}/complete` 同时提交同一空间内的 `parent_id` 和 `name`，无需重传。 |

登记超时或提交结果未知时，先用 `GET /api/v1/uploads?client_upload_id=…` 查证。重试规则见[上传登记容量](#上传登记容量)。

### 上传表示与续传

上传 JSON 固定输出可空字段。offset 不超过 length，终态有 terminal_at，COMPLETED 有
result_node_id，READY／COMMITTING／COMPLETED 有 actual_sha256。result_deleted_at 只允许在 COMPLETED 非空且不早于
terminal_at；即使结果已删除，历史 result_node_id 仍保留。HTTP
不自行产生删除证据或推进上传状态。状态和错误枚举由 [TransferResponse](TransferResponse.cc) 映射。

所有上传 JSON DTO 均包含 original_parent_id、original_name 和 target_path。original
字段来自不可变创建参数，parent_id/name 保持最后确认的目标。target_path 为 `{status:"available",segments:[...]}` 或
`{status:"unavailable",segments:null}`，仅按应用结果映射；数据库和完整性错误不能伪装为路径不可用。创建、重放和完成结果的
`UploadView::presentation` 是必填展示数据。它与 Browse 查询共用序列化，不在 HTTP 再发起查询。写入或重放已确认后，runtime
展示读取失败返回 500 COMMIT_OUTCOME_UNKNOWN；HTTP 保留该结果，不补造成功响应，也不降为可安全重试的错误。原始操作失败或提交未知保持原错误。

`DELETE /api/v1/uploads/{upload_id}/history` 不带正文、查询参数或 If-Match。非终态返回 409 UPLOAD_STATE_CONFLICT，目标不可见返回 404，提交未知返回 500 COMMIT_OUTCOME_UNKNOWN。成功返回 204，释放个人与实例记录名额，不会删除已发布文件。取消任务只会结束活动状态，仍占记录名额。

删除后，按原 ID 的 GET 和 HEAD 返回 404，按 client_upload_id 精确查找返回 `{"items":[],"next_cursor":null}`。即使后台仍需原上传行清理文件，也不能通过 HTTP 读回它。只要防重证据尚存，同键登记无论参数是否相同都返回 409 `UPLOAD_KEY_CONFLICT`。新任务使用新键。重复删除得到 404 只能说明当前不可见。

PATCH 正文是原始字节，大小 **1 字节～8 MiB**，要求唯一 Content-Length、Upload-Offset 和无参数
`application/offset+octet-stream`，编码只能缺省或 identity。缺长度为 411、零长度为 400、超限为 413、不支持的媒体为 415；拒绝
Transfer-Encoding、trailer、multipart 和 CL/TE 歧义。成功必须等 finish 确认后才返回 204 与确认偏移，输入被 HTTP
消费不代表已持久化。数据块与取消过程见[上传生命周期](STREAMS.md#上传如何暂停输入)。

### 实例内容预算

明文和加密实例都按原文件字节解释 `length`、`Upload-Offset`、SHA-256 和下载 Range。空间与贡献额度按原文计量。`GET /api/v1/admin/storage` 返回的 `retained_bytes` 在加密实例中还计入文件封装和块版本索引，`reserved_bytes` 还为可能的尾块改写预留空间。不能用这两个数推算续传偏移或磁盘剩余空间。计算规则见 [contentCharge](../../domain/transfer/Content.cc)。

Storage PUT 要求 content_budget_bytes 规范十进制字符串及唯一强标签 `"storage-<instance_id>-<revision>"`
；合法异实例绑定交应用授权后判断。GET／PUT 表示含预算、retained／reserved、磁盘采样，以及以下十进制字符串：

- pending_gc_bytes／objects、deleting_bytes／objects；deleting 是 pending 的子集。
- quarantined_bytes／objects、unavailable_bytes／objects；与 pending 分类互斥，均属于 retained，不能重复加算为额外使用量或可用空间。
- used_nodes、reserved_nodes、node_limit；节点上限取领域常量 100000。

序列化先校验计量子集和受检求和，但不会仅因异常占用使 retained＋reserved 超过预算就拒绝只读响应。磁盘采样不可用时
free_bytes、safety_margin_bytes、sampled_at 全为 null。storage ETag 取预算账本 revision，不绑定这些派生计数，revision 不另放入正文。

### 存储统计

管理员按需发送 `GET /api/v1/admin/storage/statistics`，不带查询参数或正文。成功返回 200 和 `Cache-Control: no-store`，不提供 ETag。修改预算仍须从[实例内容预算](#实例内容预算)获取条件标签。以下是加密实例在 `sampled_at` 同一快照中的统计，所有计量值均为十进制字符串。

```json
{
  "sampled_at": "2027-01-01T00:00:00.000000Z",
  "live": {"files": "3", "directories": "1", "logical_bytes": "65538"},
  "trash": {"files": "2", "directories": "2", "logical_bytes": "65538"},
  "unique_objects": "3", "unique_bytes": "65538",
  "shared_objects": "1", "extra_references": "2", "saved_bytes": "65538",
  "envelope_bytes": "688", "index_bytes": "96",
  "active_uploads": "1", "confirmed_upload_bytes": "4", "unwritten_bytes": "6",
  "reserved_bytes": "299", "retained_bytes": "66322",
  "pending_objects": "0", "pending_bytes": "0",
  "unavailable_bytes": "0", "quarantined_bytes": "0"
}
```

- 正常树不计空间根，回收树计入被移除的根及全部后代。两树共 5 个文件，按对象 ID 合并后有 3 个唯一对象，其中 1 个被多次引用。复制或保存分享可共用对象，独立上传相同内容仍分别计数。额外引用数为 5 − 3，节省的原文字节为 65538 × 2 − 65538。
- 本例没有待回收和异常对象，保留量为唯一原文、封装和索引之和，即 65538 + 688 + 96。明文实例的封装和索引均为零。待回收量包含删除中的对象。待回收、不可用和隔离字节均已计入 `retained_bytes`，不要再加一次。
- 活动上传已确认 4 字节，还需写入 6 字节。物理预留为 299 字节，含加密开销及尾块预留。上传终结后，待清理预留也可能尚未释放。不能用 `reserved_bytes` 推算剩余上传量。

## 内容下载与条件请求

GET／HEAD 内容入口拒绝 query 和正文，只复制 If-Match、If-None-Match、Range、If-Range，合计最多 100 个字段、65536 字节值。普通下载提交 `OpenDownloadCommand`，分享下载提交 `OpenSharedDownload`。应用／runtime 完成授权和文件类型／长度检查，成功后才计算条件；未授权者不能借条件响应探测摘要或长度。HEAD
的 metadataOnly=true，返回描述且不带读取流。加密实例的 ETag 同样基于原文 SHA-256，Range 和 Content-Range 使用原文偏移。HEAD 成功不保证全部文件内容可读，见[内容加密与传输](STREAMS.md#内容加密与传输)。

[DownloadResponse](DownloadResponse.cc) 使用 muduox 的条件和 Range 接口。ETag 为强标签 `"sha256-<小写摘要>"`；没有
Last-Modified，日期条件不据此生效。先普通条件再 Range：

| 求值结果                                | 响应                                                      |
|-----------------------------------------|-----------------------------------------------------------|
| 被求值的 ETag 条件非法／If-Match 不满足 | 400／412                                                  |
| If-None-Match 命中                      | 304，无 Content-Length、Content-Type、Content-Disposition |
| GET 单范围可满足                        | 206，精确长度及 Content-Range                             |
| 有效范围不可满足                        | 416，长度 0，无正文，带 Content-Range 和 ETag             |
| 非法／多范围／未知单位／空文件 Range    | 忽略 Range，使用完整表示                                  |
| HEAD 的 Range／不匹配的 If-Range        | HEAD 忽略 Range；If-Range 不匹配退回完整表示              |

附件路径 `/content` 的 200／206 带精确 Content-Length、application/octet-stream、Accept-Ranges、ETag、private,no-store、nosniff 和 attachment。ASCII
filename 固定为 download；filename* 按原名 UTF-8 字节百分号编码。HEAD 保留表示头而不发正文。其他错误使用普通 JSON 表示，HEAD
仍保留其类型和长度。响应已开始后发生读取或发送错误只能中止，不能追加一段 JSON。

### 在线预览

普通和分享文件均可用 `/preview` 替换末尾的 `/content`。两者复用上面的授权、条件与范围规则，正文都是文件原始字节。预览在授权后、条件求值前探测同一对象。HEAD 和非零 Range 也从文件开头识别类型。首块最多 32 KiB，必要时按结构定位后续块，例如跳过大 ID3 标签或定位文件末尾的 MP4 轨道。见[探测预算](STREAMS.md#预览探测与正文读取)。扩展名不决定类型，探测成功也不保证浏览器能解码整个文件。

| 类型 | 允许的 Content-Type |
| --- | --- |
| ASCII、UTF-8 和空文件 | `text/plain`，不附加 charset。HTML、SVG 和脚本源码只按纯文本展示 |
| 带 BOM 的 UTF-16 LE 或 BE | `text/plain; charset=utf-16`，保留原始字节序 |
| 图片 | `image/jpeg`、`image/png`、`image/gif`、`image/webp` |
| 音频 | `audio/mpeg`、`audio/wav`、`audio/flac`、`audio/ogg`、`audio/mp4` |
| 视频 | `video/mp4`、`video/webm`、`video/quicktime` |

MP4 根据轨道集合区分音频和视频，音轨排在视频轨前面时仍返回 `video/mp4`。QuickTime 的主品牌为 `qt` 后跟两个空格，有有效视频轨时即使扩展名为 .mp4 也返回 `video/quicktime`。纯音频 QuickTime 暂不支持。WebM 仍要求在首块中取得判型所需的信息。播放器无法解码时可切换到附件下载。

UTF-16 的 HEAD、完整 GET 和单范围 GET 均使用同一类型。客户端应先读取文件开头的 BOM 识别字节序，连续分段时保留解码状态。服务端不为非首段补 BOM，也不调整码元边界。例如原文为十六进制 `ff fe 41 00 3d d8 00 de` 时，请求 `Range: bytes=3-5` 得到以下主要响应头，正文恰为 `00 3d d8`。

```http
HTTP/1.1 206 Partial Content
Content-Type: text/plain; charset=utf-16
Content-Range: bytes 3-5/8
Content-Length: 3
Content-Disposition: inline
```

若 If-Range 不匹配而返回 200，客户端应从头重新解码。展示长度限制由客户端决定，截断处可能只有半个字符。

预览 200／206 使用 `Content-Disposition: inline`，省略文件名。响应保留精确长度、强 ETag、`Accept-Ranges: bytes`、`X-Request-ID`，并设置 `Cache-Control: private, no-store`、`X-Content-Type-Options: nosniff` 和 `Content-Security-Policy: sandbox; default-src 'none'; frame-ancestors 'none'`。304 保留 ETag 和缓存限制。

不支持的内容（例如 PDF、压缩包）或在预算内无法确认类型的文件返回 415 `PREVIEW_UNSUPPORTED`。GET 返回 JSON 错误，HEAD 不发正文。即使条件命中也不会改成 304。授权后探测时发生短读或认证失败返回 500 `INTEGRITY_ERROR`。用户仍可主动通过附件地址下载。

## 错误分类

错误描述集中在 [JsonResponse.cc](JsonResponse.cc)，操作专用转换保留不同语义。以下几类尤其不能合并处理：

| 情况                                                       | 状态与 code                                                              |
|------------------------------------------------------------|--------------------------------------------------------------------------|
| 账户登录会话达到上限 | 409 SESSION_LIMIT_REACHED |
| 分享访问会话达到上限 | 429 SESSION_LIMIT_REACHED |
| 请求媒体类型不支持／文件无法预览 | 415 UNSUPPORTED_MEDIA_TYPE／415 PREVIEW_UNSUPPORTED |
| 分享兑换限流 | 429 RATE_LIMITED |
| 来源／登录名速率限制                                       | 429 RATE_LIMITED，包括同步拒绝和已接纳任务的业务错误                     |
| 队列满、停止接纳、可重试冲突                               | 503 TEMPORARILY_UNAVAILABLE                                              |
| 查询工作量限制                                             | 503 QUERY_LIMIT_EXCEEDED                                                 |
| 逻辑额度不足／已有空间或贡献额度下调至占用量以下                | 403 QUOTA_EXCEEDED／409 QUOTA_EXCEEDED                                   |
| 上传、storage 及下载路径的磁盘不足／默认元数据写入磁盘不足 | 503 STORAGE_FULL／507 STORAGE_FULL                                       |
| 打开下载或预览、复制、保存副本或分享材料的完整性错误                           | 500 INTEGRITY_ERROR；其他操作的通用 IntegrityError 为 500 INTERNAL_ERROR |
| 提交结果未知                                               | 500 COMMIT_OUTCOME_UNKNOWN；写入可能已提交，不自动重试                   |
| 上传已终止／上传记录限额                                   | 410 UPLOAD_TERMINATED／429 UPLOAD_LIMIT_REACHED                          |

安全记录、管理审计和存储统计都可能返回 503。按 `error.code` 区分原因。例如查询工作量超过预算时，`request_id` 与响应头 `X-Request-ID` 一致。

```json
{
  "error": {
    "code": "QUERY_LIMIT_EXCEEDED",
    "message": "Service Unavailable",
    "request_id": "00000000-0000-4000-8000-000000000004",
    "details": {}
  }
}
```

事件查询可缩小时间范围或增加筛选后从首页重查。统计接口没有筛选参数，持续超限时请带请求 ID 排查。若为 `TEMPORARILY_UNAVAILABLE`，可等待服务恢复后再查。统计计量损坏返回 500 `INTERNAL_ERROR`，不返回部分统计。

上传键、偏移、长度、状态和完成阶段冲突以及实例预算冲突使用对应 409 code。文件管理的
CROSS_SPACE_MOVE、DIRECTORY_CYCLE、TREE_LIMIT_EXCEEDED、NODE_LIMIT_REACHED、RESTORE_TARGET_UNAVAILABLE 和 NOT_A_FILE 也为
409。未认证为 401，不可见资源通常由应用返回 404；这些业务结论不能由 transport 的格式检查代替。

## 读取的调度入口

[安全记录与管理审计](#安全记录与管理审计)及[存储统计](#存储统计)通过 [ActivityDispatcher](../../application/ports/ActivityDispatcher.h) 读取。事件游标与排序列表共用[签名封装](internal/CursorJson.h)，使用独立的 `v=1`、`kind=activity` 载荷，不能混用。

六类排序列表统一经 BrowseDispatcher；回收站详情和恢复分别提交 GetHistoricalTrashCommand 与 RestoreOriginalPathCommand。DriveDispatcher 负责节点修改、复制、移入回收站和永久删除。恢复条件仍完整交给应用，在身份和可见性检查后判断条件类型与版本。

上传详情 GET 经 BrowseDispatcher 提交 GetUploadHistoryCommand；HEAD 经 UploadDispatcher 提交 GetUploadCommand，并仅使用 uploadHeadResponse 输出上传头。创建、重放和完成响应继续使用 runtime 提供的 UploadView，展示字段共用白名单序列化。

## 批量操作与注销任务分页

以下路径以 `/api/v1` 为前缀。写入都接受 JSON 对象，`items` 按输入顺序包含 1～100 个不同目标。下表每项的 ID 可用大小写，重复检查使用规范化后的 ID。[保存分享副本](#保存分享副本)另有小写 ID 要求和专用回执。

| 方法与路径 | 命令 | 输入及成功回执 |
| --- | --- | --- |
| GET `/admin/user-deletions` | `ListDeletions` | 按状态筛选，返回 `items` 与 `next_cursor` |
| POST `/admin/user-deletions/batch` | `DeleteUsersBatch` | 每项 `user_id`、`if_match`，根字段 `current_password`，成功项含受理快照 `task` |
| POST `/admin/users/batch/disable` | `DisableUsersBatch` | 每项 `user_id`、`if_match` |
| POST `/admin/invites/batch/revoke` | `RevokeInvitesBatch` | 每项仅含 `invite_id` |
| POST `/admin/invites/batch/delete` | `DeleteInvitesBatch` | 每项仅含 `invite_id`，成功项只含 `id`、`outcome` |
| POST `/shares/batch/revoke` | `ShareBatch` | 每项仅含 `share_id`，撤销并保留记录 |
| POST `/shares/batch/delete` | `ShareBatch` | 每项仅含 `share_id`，删除记录 |
| POST `/nodes/batch/move` | `MoveNodesBatch` | 每项 `node_id`、`if_match`，根字段 `parent_id` 指定共同目的地 |
| POST `/nodes/batch/trash` | `TrashNodesBatch` | 每项 `node_id`、`if_match`，成功项含 `trash_id` |
| POST `/trash/batch/restore` | `RestoreTrashBatch` | 每项 `trash_id`、`if_match`，成功项含 `node_id` |
| POST `/trash/batch/purge` | `PurgeTrashBatch` | 每项 `trash_id`、`if_match` |

注销任务、禁用用户和撤销邀请交给 `ManagementBatchDispatcher`，删除邀请交给 `HistoryDeletionDispatcher`，分享操作交给 `ShareDispatcher`，节点与回收站操作交给 `DriveBatchDispatcher`。

注销任务列表仅接受 `state`、`limit`（默认 100，范围 1～200）和签名 `cursor`。`state` 可取 `PROCESSING`、`BLOCKED` 或 `COMPLETED`。每次翻页重新授权、读取当时的快照，按受理时间降序、同时间原用户 ID 升序排列。完成任务的 `login_name` 为 null。末页的 `next_cursor` 为 null，空页的 `items` 为 []。游标限 2048 字节，HTTP 验签并校验集合，应用复核实例、操作者、筛选和页大小。切换状态或页大小时，从无游标的首页重新查询。正文上限为 128 KiB。

批量写入禁止查询参数和请求级 If-Match。除撤销和删除邀请及分享外，每项必填 `if_match`，值为包含双引号的强 ETag 字符串。缺字段或标签语法错误会整批返回 400；语法合法但绑定或版本不匹配，可在该目标的回执中返回 `REJECTED / PRECONDITION_FAILED`。HTTP 校验整份输入后提交，目标可见性及条件是否匹配由应用逐项判断。Cookie 写入需要通过同源和 CSRF 检查。管理员代办注销保留自己的 Cookie。

批量请求和回执各限 64 KiB。有逐项结果时返回 200，每项含原目标 `id` 和 `outcome`。成功项为 `SUCCEEDED`，另三种状态用 `code` 说明原因：`REJECTED` 表示已确认该项没有写入，`UNKNOWN` 表示提交结果未知，`NOT_EXECUTED` 表示该项未开始。单项目标冲突可以与后续成功同时出现。提交未知项的 `code` 固定为 `COMMIT_OUTCOME_UNKNOWN`，剩余项以相同的码标记为 `NOT_EXECUTED`。其他未执行项用 `AUTHORIZATION_CHANGED`、`BUDGET_EXCEEDED` 或 `SERVICE_UNAVAILABLE` 表明停止原因。

有效邀请也可以删除。已删除或未知 ID 的对应项返回 `REJECTED / NOT_FOUND`，可继续下一项。

回执丢失后，管理员可用原用户 ID 单查永久注销任务；禁用查目标用户的当前状态，移动查节点当前父目录。回收站条目可能因恢复、清除或到期而消失，单凭缺席无法判定是哪次写入生效。请求 ID 用于关联诊断和审计，不提供幂等保证，应先核对目标再决定下一次操作。各路由的核对方式见 [OpenAPI](../../../api/openapi.yaml)。

## 传输策略

以下路径以 `/api/v1` 为前缀，均拒绝查询参数。GET 和 PUT 成功时都返回 200、当前表示和强 ETag。

| 方法 | 路径 | 表示 |
| --- | --- | --- |
| GET | `/users/me/download-concurrency` | 本人的下载并发，与上传并发字段相同 |
| GET、PUT | `/admin/users/{user_id}/download-concurrency` | 管理员读取或更新目标账户的下载并发 |
| GET | `/users/me/upload-concurrency` | 本人的 `user_id`、`default`、`override`、`instance_max`、`effective` |
| GET、PUT | `/admin/users/{user_id}/upload-concurrency` | 管理员读取或更新同一账户策略 |
| GET、PUT | `/admin/transfer-rate-defaults` | `configured`、`override`、`effective` 三对上传／下载速率 |
| GET、PUT | `/admin/users/{user_id}/transfer-rates` | `user_id`、`default`、`override`、`effective` |
| GET | `/users/me/transfer-rates` | 本人同一速率表示 |

实例默认可同时接纳 5 条上传和 8 条下载，每账户默认上传 2 条、下载 4 条。预览和附件共用下载名额。四项配置均为 1～16。每个方向的 `effective` 取账户覆盖值（继承时取默认值）与本方向 `instance_max` 的较小值。下调并发只影响新接纳，正在进行的流仍可完成。

并发 PUT 仅接收 `{"override":3}` 形式的对象。允许 1～16 或 null，null 恢复继承，有效值受实例总量约束。速率 PUT 同时提交两个方向，如 `{"upload_kib_s":0,"download_kib_s":null}`。每个方向接受 0～1048576 的整数 KiB/s，0 解除账户这一层的限速，实例总带宽仍按方向生效，null 继承上一层。用户覆盖优先于在线默认，再回退到启动配置。只修改一个方向时，另一字段传最近 GET 中的覆盖值。

速率表示中的 `effective` 只反映账户策略。实例总速率由[启动配置](../../../deploy/config.toml)中的 `max_upload_rate_kib_s_total` 和 `max_download_rate_kib_s_total` 分别控制，修改后重启生效。这两个值不参与账户策略的 ETag。实际传输同时受两层预算约束，见[正文授额](STREAMS.md#正文如何等待账户速率额度)。

四个 PUT 均要求管理员身份及 If-Match；Cookie 写入还需同源与 CSRF 检查。将 GET 的 ETag 原样提交。缺少条件返回 428，格式、字段或范围错误返回 400，合法条件在授权后比较，陈旧条件返回 412。成功的 GET 和 PUT 都返回 200、完整表示和强 ETag。相同覆盖值可返回原版本。

上传（`uc`）和下载（`dc`）并发条件分别绑定实例、账户、策略版本、方向默认值及该方向的实例上限。账户默认速率条件（`rd`）包含默认策略版本和配置速率，账户速率条件（`ur`）还包含账户与账户策略版本。因此即使账户覆盖没有变化，账户默认速率的更新也可能使手中的账户 ETag 过时。收到 412 后重新 GET，按最新覆盖值重新决定要写入的两个方向。收到 500 `COMMIT_OUTCOME_UNKNOWN` 时先重读并核对写入结果。

同一个上传 ID 已有 PATCH 时返回 409 `UPLOAD_BUSY`。匿名下载池满返回 429 `DOWNLOAD_CONCURRENCY_LIMIT_REACHED`。账户上传或下载名额用尽分别返回 429 `UPLOAD_CONCURRENCY_LIMIT_REACHED` 或 `DOWNLOAD_CONCURRENCY_LIMIT_REACHED`。实例对应方向已满或队列拒绝接纳返回 503 `TEMPORARILY_UNAVAILABLE`。HEAD 不占正文名额。PATCH 断连或提交未知后先 HEAD 核对持久 Upload-Offset，再决定续传位置。

## 上传登记容量

`GET /api/v1/users/me/upload-capacity` 只查询会话本人，拒绝查询参数和正文。200 响应中的 `active_count` 和 `record_count` 是十进制字符串，分别统计活动任务和包含终态历史在内的全部记录。四项阈值与三项期限是整数。快照不预留名额，实际登记以 POST 结果为准。

| 配置字段 | 默认值 | 登记失败时的 `error.details.reason` |
| --- | --- | --- |
| `max_active_uploads_per_user` | 128 | `USER_ACTIVE` |
| `max_active_uploads_total` | 0 | `INSTANCE_ACTIVE` |
| `max_upload_records_per_user` | 0 | `USER_RECORDS` |
| `max_upload_records_total` | 0 | `INSTANCE_RECORDS` |

每账户活动上限必须为正数，其余三项设为 0 表示该层不限。新登记触及多个上限时，429 `UPLOAD_LIMIT_REACHED` 按表中顺序报告首个命中原因。客户端按 `error.details.reason` 决定何时继续登记。

- 活动数满时，先推进已登记的任务。暂停或断线仍占活动名额，任务进入终态才释放名额。
- 记录总数满时，服务会尝试清除一批符合条件的到期历史，再检查容量。取消任务仍保留记录。成功删除历史会同时释放个人和实例记录名额。

例如，账户有一条正在上传的任务和一条已取消但未删除的历史，快照返回 `"active_count":"1"` 和 `"record_count":"2"`。即使管理员重启时将账户记录上限降为 1，已有任务仍可续传、完成或取消。

重试创建时使用相同的 `client_upload_id` 和原始参数。记录仍在时，满额也可返回原任务。已删除记录的防重证据仍在时，同键返回 409 UPLOAD_KEY_CONFLICT。新任务使用新键。两类 409 的处理见[上传重名时如何继续](#上传重名时如何继续)。

`upload_idle_timeout_days` 和 `upload_max_lifetime_days` 默认分别为 7、30 天，登记时固定，按最近有效进度与最长寿命中较早的期限到期。`upload_history_retention_days` 默认 7 天，进入终态时确定最早清除时间。快照展示当前配置，已有任务以自身的 `expires_at` 为准。达到最早清除时间后，服务还需确认临时文件已清理、物理预留已释放，才可删除历史。
