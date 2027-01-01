# 部署与维护

本文以 Ubuntu 24.04 上的单机部署为例：nginx 提供 HTTPS 入口，将 API 请求转发给本机的 ANOF；systemd 负责启动和停止服务。

开始前，请先完成源码根目录 `BUILDING.md` 中的编译和安装。下面使用这些路径，你可以按自己的机器调整：

| 内容     | 示例位置                       |
|----------|--------------------------------|
| 程序     | `/usr/local/bin/anof`          |
| 部署示例 | `/usr/local/share/anof/deploy` |
| 实例数据 | `/var/lib/anof/instance`       |
| 服务地址 | `https://cloud.example.test`   |

还需要安装 nginx，并为自己的域名准备 HTTPS 证书和私钥。示例不会申请或续期证书，这部分请使用你熟悉的证书工具。

## 创建实例

用专门的系统账户运行 ANOF，并给它一个空的数据目录。如果已经创建过 `anof` 账户，请跳过创建账户的命令。

```sh
sudo useradd --system --home-dir /var/lib/anof --shell /usr/sbin/nologin anof
sudo install -d -o anof -g anof -m 0700 /var/lib/anof
sudo -u anof mkdir -m 700 /var/lib/anof/instance
```

### 选择文件内容的存储方式

默认按明文保存文件。如果希望上传中的数据和已经存好的文件都以密文落盘，在下面的 `init` 命令中加上
`--content-key-file /etc/anof/keys/content.key`。请在初始化前做好选择，之后改配置无法转换已有文件。

下面的命令只用于**首次生成**密钥。它会创建 32 字节的随机文件，遇到已有文件就停止。

```sh
sudo install -d -o root -g root -m 0755 /etc/anof/keys
sudo sh -c 'umask 077; dd if=/dev/urandom of=/etc/anof/keys/content.key bs=32 count=1 iflag=fullblock oflag=excl status=none' &&
  sudo chmod 0400 /etc/anof/keys/content.key &&
  sudo chown anof:anof /etc/anof/keys/content.key
```

请用独立的安全存储保管一份密钥副本。**丢失全部密钥副本后，原实例和它的备份都无法恢复。**
ANOF 运行时要能读取密钥，文件名、目录、账户等元数据仍在数据库中。请继续保护数据库、备份和服务账户。

### 初始化

```sh
sudo -u anof /usr/local/bin/anof init --root /var/lib/anof/instance \
  --admin-login admin --admin-display-name Administrator --development-http \
  --content-budget-bytes 10737418240 \
  --private-bytes 10737418240 --private-nodes 10000 \
  --public-bytes 10737418240 --public-nodes 10000 \
  --contribution-bytes 10737418240 --contribution-nodes 10000
```

程序会要求输入并确认管理员密码，输入时不显示字符。密码为 8～64 个允许的 ASCII 字符，不要写进命令行或环境变量。

示例将内容预算和各项额度设为 10 GiB、节点数设为 10000。初始化不会立即分配这些空间。

成员的额度按文件原始大小计算，实例内容预算则按实际保存的对象和上传预留计算。复制文件会增加成员用量，但两个文件共用的内容只占一份预算。加密实例还要为文件头、封口、每块的认证信息和版本索引留出空间，上传时还可能同时保留两份尾块。因此，即便成员额度足够，实例也可能放不下同等大小的文件。磁盘上还要给数据库、日志和备份留出余量。

实例目录必须为空、属于运行账户且权限为 0700，路径不能包含符号链接或 `..`。nginx 只代理请求，实例目录应仅允许服务账户访问。

这里的 `--development-http` 只用于生成初始配置，初始化不会启动服务。下一步将它改为 HTTPS 代理配置。

## 配置 ANOF

复制 [config.toml](config.toml)，修改后保存为自己的配置文件。示例中的 `[content]` 使用明文模式。
如果初始化时启用了加密，请保留实例初始配置里的整个 `[content]` 段。例如：

```toml
[content]
mode = "xchacha20poly1305-v1"
key_file = "/etc/anof/keys/content.key"
```

确认服务账户能在 systemd 的运行环境里读到这个文件。示例服务启用了 `ProtectHome`，不要将密钥放在家目录。
外部挂载的密钥目录需要在服务启动前就绪。

另外，请检查以下几项：

| 配置项                   | 示例值与含义                                        |
|--------------------------|-----------------------------------------------------|
| `listen_address`、`port` | `127.0.0.1`、`8080`，供本机 nginx 连接              |
| `development_http`       | `false`，使用 HTTPS 代理模式                        |
| `web_enabled`            | `true`，允许 Cookie 会话                              |
| `public_origin`          | 你的完整服务地址，例如 `https://cloud.example.test` |
| `trusted_proxies`        | `["127.0.0.1"]`，只接受本机代理转发的来源信息       |

如果使用非默认 HTTPS 端口，服务地址也要包含端口。ANOF 和 nginx 中填写的域名、端口需要一致，否则浏览器请求会被拒绝。

保留初始配置，再安装修改后的完整文件。将下面的 `/path/to/config.toml` 换成实际位置：

```sh
sudo -u anof cp /var/lib/anof/instance/.anof/config.toml /var/lib/anof/config.before-production.toml
sudo install -o anof -g anof -m 0600 /path/to/config.toml /var/lib/anof/instance/.anof/config.toml
sudo -u anof /usr/local/bin/anof --json config validate --root /var/lib/anof/instance
```

配置检查通过后再继续。也可以用 `config show --root /var/lib/anof/instance` 查看配置。ANOF 只需监听回环地址，不必向外开放
8080 端口。

### 登录有效期和会话上限

在 `config.toml` 中找到下面一段。没有这一段时，可以把它加在文件末尾。修改后检查配置并重启服务。

```toml
[sessions]
lifetime_days = 7
max_active_per_user = 32
```

`lifetime_days` 可设为 1～365 天，每天按 24 小时计算。到期时间在登录时确定，持续使用不会续期。修改配置不会改变已经签发的到期时间。

`max_active_per_user` 可设为 1～128。每次登录占一个名额，同一台设备也可能有多条登录。Cookie 和 Bearer 共用上限，分享链接的访问凭据另计。调低上限不会把已有登录挤下线。例如，从 5 调到 3 时，如果已有 4 条有效登录，至少要退出两条才能再次登录。

### 设置新成员的默认额度

`init` 的 `--private-bytes`、`--private-nodes` 决定新成员的私有空间额度，`--contribution-bytes`、`--contribution-nodes` 限制这个成员在公共空间中可以贡献多少内容。公共空间本身还有一份共享总额度。

服务运行时，管理员可以通过 [HTTP API](../api/openapi.yaml) 调整这两组默认值。例如，要给之后注册的成员分配 10 GiB 私有空间和 1 GiB 公共贡献额度：

1. 请求 `GET /api/v1/admin/quota-defaults`，保存响应头中的 `ETag`。
2. 请求 `PUT /api/v1/admin/quota-defaults`，把标签连同双引号放入 `If-Match`，以 `application/json` 提交完整的两组值。

```json
{
  "private": {"bytes": "10737418240", "nodes": "10000"},
  "contribution": {"bytes": "1073741824", "nodes": "1000"}
}
```

字节数和节点数都写成十进制字符串。字节数可以为 0，两组节点数都至少为 1，私有空间根目录占一个节点。修改只影响之后注册的成员。收到 412 时先重新读取并核对两组值，停机调整账户数量上限也可能让旧标签失效。

### 控制并发和带宽

管理员通过 `GET /api/v1/admin/overview` 查看在册人数、活动分享数、存储用量、默认额度、速率和当前传输限制。修改配置文件后需要重启才能生效。在线修改配额、速率或存储预算前，请从对应的独立接口读取最新的 ETag。

只想刷新正在传输的数量时，用 `GET /api/v1/admin/runtime`。其中 `concurrent_downloads` 已经包括 `anonymous_downloads`，不要再把两项相加。

上传和下载分开计数。同一账户在多台设备上的下载和预览一起算。例如，一名成员正在下载三个文件，又打开一个视频。按默认设置，视频读取期间就用满了这个账户的四个下载名额。

| 限制 | 上传 | 下载和预览 | 默认值（上传 / 下载） |
| --- | --- | --- | --- |
| 实例并发数 | `max_concurrent_uploads_total` | `max_concurrent_downloads_total` | 5 / 8 |
| 每个账户的并发数 | `default_concurrent_uploads` | `default_concurrent_downloads` | 2 / 4 |
| 实例总速率 | `max_upload_rate_kib_s_total` | `max_download_rate_kib_s_total` | 各 0 |
| 每个账户的速率 | `default_upload_rate_kib_s` | `default_download_rate_kib_s` | 各 0 |

并发数可设为 1～16，速率为 0～1048576 KiB/s，0 表示这一层不限速。例如，想给家庭网络留出带宽，可把 `max_download_rate_kib_s_total` 设为 2048。所有成员和匿名访客下载或预览文件时，合起来最多持续使用 2 MiB/s。限速约束的是总量，不保证每条连接均分带宽。

管理员可通过 [HTTP API](../api/openapi.yaml) 在线调整成员的并发数、速率和全体成员的默认速率。清除成员设置后恢复继承，清除在线默认速率后使用启动配置。实例上限始终生效。调低并发数后，正在传输的文件可以继续，新请求要等名额空出。

### 上传暂停后还能保留多久

默认情况下，连续 7 天没有写入新进度的上传会到期，从登记算起最多保留 30 天。两项分别由 `upload_idle_timeout_days` 和 `upload_max_lifetime_days` 控制，前者不能大于后者。已结束的上传记录默认再保留 7 天（`upload_history_retention_days`）。这三项都可以设为 1～3650 天。前两项在登记时确定，后一项在任务结束时确定，重启改配置不会缩短已经确定的期限。

暂停或中断的上传仍占活动名额和预留空间。每个账户默认最多有 128 个活动上传（`max_active_uploads_per_user`，1～100000），全实例可另设 `max_active_uploads_total`（0～100000）。如果要限制活动任务和未删除的历史记录总数，可设 `max_upload_records_per_user` 和 `max_upload_records_total`（0～2147483647）。这三项可选上限默认都为 0，表示不限制。

满额只会阻止新登记。取消任务可以腾出活动名额，但仍保留记录。用 `DELETE /api/v1/uploads/{upload_id}/history` 删除已结束的记录，会立即释放个人和实例的记录名额，不影响已经上传的文件。防重信息仍在时，使用原 `client_upload_id` 登记会返回 `409 UPLOAD_KEY_CONFLICT`。重新上传请使用新的登记键。

到期记录要等相关文件清理完毕才会删除。后台每次分别检查最多 `upload_scan_batch_size` 条活动记录和待清理记录，默认各 64 条。每批最多删除 `upload_history_prune_batch_size` 条到期历史，默认 100 条。两项可设为 1～200。

### 分享设置

`[sharing]` 是可选配置段。只需填写要改的项，下面列出的是[示例配置](config.toml)中的默认值。

| 设置 | 默认值 | 可选范围 |
| --- | ---: | --- |
| 未指定期限时的天数 `default_expiration_days` | 7 | 1～3650 |
| 最长有效天数 `max_expiration_days` | 365 | 1～3650 |
| 每人最多同时生效的链接数 `max_active_shares_per_user` | 1000 | 1～100000 |
| 实例最多同时生效的链接数 `max_active_shares_total` | 10000 | 1～1000000 |
| 失效历史保留天数 `share_history_retention_days` | 30 | 1～3650 |
| 访客凭据的有效分钟数 `access_session_lifetime_minutes` | 120 | 1～10080 |
| 匿名下载总并发数 `max_concurrent_anonymous_downloads` | 3 | 1～16 |
| 匿名下载总速率 `max_anonymous_download_rate_kib_s` | 1024 | 1～1048576 KiB/s |

默认有效期不能超过最长期限。修改期限不改变已创建链接的到期时间，调低名额也不会自动撤销已有链接。历史保留期按当前设置从链接失效时算起。

默认情况下，所有匿名访客跨链接共用 3 个下载名额和 1 MiB/s 带宽，预览也算在内。已登录的访客使用自己的额度。两种访问都算入实例总量，其他人访问你的分享不会占用你的个人下载名额。

### 修改账户数量上限

停止服务后，用运行 ANOF 的账户执行以下命令。示例先查看当前占用，再把上限设为 20。

```bash
sudo -u anof /usr/local/bin/anof users limit show --root /var/lib/anof/instance
sudo -u anof /usr/local/bin/anof users limit set --root /var/lib/anof/instance --max-users 20
```

上限为 1～10000，不能小于当前占用。管理员和禁用的账户都占名额，已经受理注销的账户不再占用。此设置随数据库备份和恢复，无需修改 TOML。

## 配置 nginx

以 [nginx/anof.conf](nginx/anof.conf) 为模板，替换服务域名、证书和私钥路径。若监听端口有调整，同步修改 `proxy_pass`。

在 nginx 的 `http {}` 中加载整份文件一次。更新已有配置时，请同时引入 `server` 外的 `map`，它负责保留下载和预览响应的 `private, no-store` 缓存指令。Ubuntu 通常可以使用 `/etc/nginx/conf.d/`，安装前请确认主配置包含该目录：

```sh
sudo install -d -o www-data -g adm -m 0750 /var/log/anof/nginx
sudo install -m 0644 /path/to/anof.conf /etc/nginx/conf.d/anof.conf
sudo nginx -t
```

如果沿用旧的代理配置，请对照[站点模板](nginx/anof.conf)检查 API 所在的 `location` 中的转发设置。用 `proxy_set_header X-Forwarded-For $remote_addr;` 覆盖请求方传来的地址。模板关闭了默认的请求头透传，需要加上 `proxy_set_header User-Agent $http_user_agent;`，ANOF 才能从请求头识别客户端和平台。

保留模板里的请求头转发设置。分享需要 `Cookie` 或 `X-ANOF-Share`，分段读取需要 `Range`、`If-Range` 和条件头。使用 Cookie 写入时还要转发 `Origin` 和 `X-ANOF-Request`。不要把请求头或分享凭据写进日志。

模板开启 HSTS，浏览器访问后会记住使用 HTTPS。启用前应确保域名和证书可持续使用。它只监听 443，没有配置 HTTP 跳转或证书验证站点。

## 启动并检查服务

安装 [systemd 服务文件](systemd/anof.service)：

```sh
sudo install -m 0644 /usr/local/share/anof/deploy/systemd/anof.service /etc/systemd/system/anof.service
sudo systemd-analyze verify /etc/systemd/system/anof.service
sudo systemctl daemon-reload
sudo systemctl start anof
sudo systemctl status anof --no-pager
sudo journalctl -u anof -n 50 --no-pager
sudo systemctl reload nginx
curl --fail https://cloud.example.test/health/ready
```

记得将最后一行的域名换成自己的地址。ANOF 日志中的 `ANOF_READY` 表示服务已启动，就绪探针返回 {"status":"ready"} 表示 HTTPS 入口可以访问服务。

建议先创建一个目录，上传一个小文件，再下载核对内容。确认访问正常后，设置开机启动：

```sh
sudo systemctl enable anof
```

systemd 示例只允许服务写入 `/var/lib/anof`，并禁止访问用户家目录。如果更改数据路径，要同时调整服务文件中的工作目录、两条启动命令和
`ReadWritePaths`。程序和库应由管理员维护，不授予服务账户写权限。

## 停止服务

```sh
sudo systemctl stop anof
sudo systemctl is-active anof
sudo journalctl -u anof -n 50 --no-pager
```

停止时 ANOF 会等待请求和后台工作结束，再释放实例锁。示例服务最多等待 120 秒，超时后 systemd
会强制结束进程。如果发生这种情况，保留日志并检查原因，不要删除锁文件或重新创建数据库。

本地检查、备份、恢复和密码重置都需要先停止服务。可以用下面的命令确认配置可读取且实例锁可取得：

```sh
sudo -u anof /usr/local/bin/anof --json config validate --root /var/lib/anof/instance
```

## 备份与恢复

备份前停止服务，在实例目录外准备一个工作目录。备份和恢复的目标路径必须尚不存在，每次操作请选用新名称。

```sh
sudo -u anof mkdir -m 700 /var/lib/anof/maintenance
sudo -u anof /usr/local/bin/anof --json backup \
  --root /var/lib/anof/instance \
  --output /var/lib/anof/backup-new \
  --work-dir /var/lib/anof/maintenance
```

备份保留文件、目录、回收站、用户密码哈希和分享历史，不保留会话、邀请码、分享凭据和上传任务。加密实例的文件仍以密文保存，备份里没有内容主密钥。请限制备份目录的访问权限，将副本转存到其他设备，并另行保护包含元数据的整个备份包。

如果实例中有隔离文件，备份默认会拒绝。确认不需要将这些文件纳入备份时，可以使用 `--exclude-quarantine`，排除项会记录在备份中。

恢复时使用新目录，提供包含 `[content]` 的目标配置。若省略 `[sessions]` 或 `[sharing]` 中的设置，将采用默认值。

```sh
sudo -u anof /usr/local/bin/anof --json restore \
  --backup /var/lib/anof/backup-new \
  --root /var/lib/anof/restored-new \
  --config /var/lib/anof/instance/.anof/config.toml \
  --work-dir /var/lib/anof/maintenance
sudo -u anof /usr/local/bin/anof --json fsck \
  --root /var/lib/anof/restored-new --full \
  --work-dir /var/lib/anof/maintenance
```

示例沿用原配置，也可以提供为新服务器准备的配置。恢复加密实例时，将独立保管的原密钥放在新机器上，`key_file` 可以改为新的绝对路径。请勿生成替代密钥。

建议定期在独立目录演练恢复。完成上面的完整检查后，用独立端口启动恢复实例，重新登录并核对额度、下载旧文件，再上传一个新文件，重启后确认仍能下载。演练期间保留原实例和备份。

正式切换时，将 systemd 的 `ExecStartPre` 和 `ExecStart` 中的实例路径改为恢复目录，再执行
`daemon-reload` 和 `start`。保留原实例，等重新登录、核对目录和下载文件都正常后再决定如何处理它。

恢复后需要重新登录。备份保留的安全记录仍可能显示此前的登录，这些记录不能用来恢复会话。新实例生成独立的邀请和分享密钥。旧邀请码无法注册，旧分享链接无法访问，保留的分享历史也无法回看原令牌。请重新邀请尚未加入的成员，并按需重新分享文件。不要直接把备份文件覆盖到正在使用的实例上。

## 检查和修复

`fsck` 用来检查目录、引用、用量和内容文件。默认的快速检查可以发现长度、文件封装和尾槽异常。要确认内容可读，请加上 `--full`。它会逐块验证加密文件，并核对原文 SHA-256，文件多时需要更长时间：

```sh
sudo -u anof /usr/local/bin/anof --json fsck \
  --root /var/lib/anof/instance --full \
  --work-dir /var/lib/anof/maintenance
```

需要修复时，先生成计划，查看它准备修改什么，再执行：

```sh
sudo -u anof /usr/local/bin/anof --json fsck --repair \
  --root /var/lib/anof/instance \
  --work-dir /var/lib/anof/maintenance \
  --plan-out /var/lib/anof/repair-new.json
sudo -u anof /usr/local/bin/anof --json fsck \
  --apply-plan /var/lib/anof/repair-new.json --confirm-repair \
  --root /var/lib/anof/instance \
  --backup-dir /var/lib/anof/repair-original-new \
  --work-dir /var/lib/anof/maintenance
```

如果还要做停机备份，先备份，再生成修复计划。期间如果启动过服务或数据库旁文件发生变化，请重新检查并审阅新计划。计划文件和原始副本目录都使用新路径。修复保存的原始副本用于保留修改前的现场，与 `backup` 生成的备份不同，不能交给 `restore`
使用。修复也不能重新生成已经丢失的文件内容。

检查发现问题时可能返回退出码 4，同时输出报告。退出码 5 表示 I/O 或结果输出失败，6
表示无法确定修改是否完成；遇到这些情况应先查看报告，保留临时目录和副本，不要因命令失败就假定没有修改、直接重试。参数错误为
2，已知拒绝为 3，未发生修改的取消为 130。

忘记管理员密码时，可在停机后执行：

```sh
sudo -u anof /usr/local/bin/anof admin reset-password --root /var/lib/anof/instance
```

输入新密码后，原有登录会话会被撤销，文件内容不变。

## 管理登录会话

登录后请求 `GET /api/v1/auth/sessions`，可以看到自己的有效登录和上限 `max_active_sessions`。列表按登录时间从新到旧排列。每条记录包含登录方式、创建时间和到期时间，用 `current: true` 认出发出请求的会话。同一设备可以出现多次，别把第一条当成当前登录。

用 `source_ip` 查看登录时的来源地址。登录请求可选填 `client_name`（1～64 个 UTF-8 字节），省略时服务会尝试从 User-Agent 识别名称。名称和平台 `platform` 都可能为空。两者来自客户端提供的信息，只能辅助辨认设备。

| 想做什么 | 请求 |
| --- | --- |
| 退出另一条登录 | `DELETE /api/v1/auth/sessions/{session_id}`，使用列表里的标识 |
| 只保留当前登录 | `POST /api/v1/auth/sessions/revoke-others` |
| 退出当前登录 | `DELETE /api/v1/auth/session` |

三个请求都不带正文，成功时返回 204。使用 Cookie 时还要发送同源 `Origin` 和 `X-ANOF-Request: 1`。如果请求中断或返回 `COMMIT_OUTCOME_UNKNOWN`，先重新查询会话列表，再决定是否重试。退出登录会阻止后续请求，已获准的下载或预览可以继续。

登录返回 `409 SESSION_LIMIT_REACHED` 时，用仍在线的会话退出不需要的登录。如果没有可用的登录，可以等已有会话到期，或请管理员调整[会话上限](#登录有效期和会话上限)。反复提交密码可能触发请求限流。

## 查看安全记录和管理操作

如果在会话列表中看到陌生设备，可以先退出那条登录，再查最近的登录记录。即使会话已经退出，保留期内的登录记录仍可查到。

| 想查看的记录 | 请求示例 |
| --- | --- |
| 自己最近的登录和会话变动 | `GET /api/v1/users/me/security-events?category=session&limit=20` |
| 某个账户的密码错误记录（管理员） | `GET /api/v1/admin/users/{user_id}/security-events?type=login_failed` |
| 邀请相关的管理操作（管理员） | `GET /api/v1/admin/audit-events?category=invitation` |

这些请求使用正常登录凭据。结果按时间从新到旧排列。下一页沿用原筛选和页长，把 `next_cursor` 作为 `cursor` 传回。服务重启后从第一页重新查。完整筛选条件见 [HTTP API](../api/openapi.yaml)。

只有已启用账户的密码错误才可能留下失败记录。同一服务进程对同一账户和来源 IP 在 60 秒内最多采样一次，繁忙时可能漏记。不能用记录条数推算尝试次数。账户开始注销后，管理员仍可按原 ID 查历史，但看不到登录地址、客户端名称和平台。

要调整保留期，在 `config.toml` 顶层（第一个表头之前）设置 `audit_retention_days`，默认 90 天，范围 7～3650 天。重启后查询按新期限返回结果。后台分批清理过期记录，`audit_batch_size` 默认每批合计 200 条，可设为 1～1000。延长保留期无法找回已清理的记录。

## 查看存储明细

管理员想知道空间用在哪里时，可以请求 `GET /api/v1/admin/storage/statistics`。例如，把一个 10 MiB 的文件复制一份，两份文件合计占用 20 MiB 的逻辑额度，底层仍只引用一个 10 MiB 的内容对象。移入回收站只是改变归类。即使永久删除其中一份，另一份仍在使用这个对象。

统计会分别列出加密开销、上传进度和物理预留。预留量可能包含加密和临时写入所需的空间，不能当作还需上传的字节数。待回收的对象已算在保留量中，无需重复相加。

日常查看预算用 `GET /api/v1/admin/overview` 即可。明细查询需要汇总整个实例，建议按需调用。如果持续返回 `503 QUERY_LIMIT_EXCEEDED`，请保留请求 ID 排查，避免频繁重试。

## 邀请成员

管理员通过 `POST /api/v1/admin/invites` 创建邀请。提交 `{}` 时，邀请码可用一次，七天后过期。把邀请码私下发给要加入的成员。只要还有可用次数，拿到有效邀请码的人就能用它注册。

如果忘了保存邀请码，可以从 `GET /api/v1/admin/invites` 返回的列表中找到邀请 ID，再按下表操作。路径均相对于 `/api/v1/admin/invites`，请求和响应字段见 [OpenAPI](../api/openapi.yaml)。

| 想做什么 | 请求 | 结果 |
| --- | --- | --- |
| 再看一次邀请码 | `POST /{invite_id}/reveal`，提交 `{}` | 返回原码，不消耗次数，也不延长有效期。失效后仍可查看 |
| 让邀请码立即失效 | `POST /{invite_id}/revoke`，不带正文 | 撤销邀请，保留记录 |
| 删除邀请 | `DELETE /{invite_id}/history`，不带正文 | 同时停止注册并删除记录，无法回看 |
| 批量撤销或删除 | `POST /batch/revoke` 或 `POST /batch/delete`，提交 `{"items":[{"invite_id":"…"}]}` | 每批 1～100 个不同的 ID。收到 200 后仍需逐项检查结果 |

想保留使用次数等信息时，选择撤销。无需保留时，可以直接删除仍有效的邀请。两种操作都不会影响已注册的成员。

## 分享文件和目录

可以分享自己私有空间中的文件和非根目录。同一个文件能创建多条链接，例如给家人和临时访客分别创建，到期时间、密码和撤销操作互不影响。公共空间暂不支持分享。

例如，要创建一个有效期为 3 天的分享，请用自己的账户向 `POST /api/v1/shares` 发送下面的 JSON。把 `node_id` 换成要分享的文件或目录 ID，每次新建分享都生成一个新的 `client_share_id`。

```json
{
  "node_id": "00000000-0000-4000-8000-000000000002",
  "client_share_id": "00000000-0000-4000-8000-000000000001",
  "expiration_days": 3
}
```

省略 `expiration_days` 时采用[默认期限](#分享设置)。需要密码时再添加 `password` 字段。服务返回分享 ID 和令牌。只有分享者能回看令牌，密码无法回看。忘记密码或需要改期限时，请创建新分享并撤销旧链接。不要将令牌放入请求路径、查询参数或日志。访客如何换取临时访问凭据，见 [OpenAPI](../api/openapi.yaml) 中的 `openShare`。

访客打开有效链接时能看到分享者的脱敏名称，例如 `测试` 显示为 `测***`。如果设置了密码，访客在输入密码前就能看到这条提示。单字名称会露出这个字，不同账户也可能显示相同的提示。

目录分享会反映目录当前的内容。后来移入的文件也能访问，移出的文件不再可见。将分享目标或其祖先移入回收站会使链接失效，从回收站恢复不会重新开放访问。

想立即停止访问但保留历史，用 `POST /api/v1/shares/{share_id}/revoke`。不需要保留记录时，用 `DELETE /api/v1/shares/{share_id}/history`。这两个请求都不带正文。两者都会释放活动分享名额。已经获准的读取可继续，新的请求会被拒绝，包括断点续传和播放器请求下一段内容。访问次数和下载次数仅供参考，预览和保存副本都不增加下载次数。

正常重启后，尚未失效的链接仍能使用，访客需要重新兑换访问凭据。从备份恢复时则需要重新分享。

### 保存分享副本

访客登录后可以把分享中的文件或整个目录保存到自己的私有空间。副本占用接收者的容量和节点额度。以后即使分享者改名、删除原件或撤销链接，副本仍可独立使用。

调用 `POST /api/v1/shared/{share_id}/save` 时要同时带上账户凭据和这条分享的短期凭据。下面的 `parent_id` 是接收者的目标目录，`node_id` 来自分享根或分享目录列表。

```json
{
  "parent_id": "00000000-0000-4000-8000-000000000001",
  "items": [
    { "node_id": "00000000-0000-4000-8000-000000000002" }
  ]
}
```

一次可选 1～100 项，展开后合计最多 1,000 个节点。不要同时选择一个目录和它的子项，否则整批请求都会被拒绝。目标里有同名文件时不会覆盖，其他项仍可能成功。收到 200 后要逐项检查 `outcome`，成功项的 `result_node_id` 是副本 ID。连接中断或结果为 `UNKNOWN` 时，先检查目标目录，不要自动重发整批请求。

## 在线预览

普通文件使用 `/api/v1/nodes/{node_id}/preview`，分享文件使用 `/api/v1/shared/{share_id}/nodes/{node_id}/preview`，凭据和下载时相同。先用 HEAD 查看类型和长度，再用 GET 读取原文。服务器按文件内容识别格式，必要时会跳过较大的标签或媒体数据，查找音视频轨道。如果无法预览，例如 PDF 或压缩包，服务器会返回 415，用户仍可选择下载原文件。

带 BOM 的 UTF-16 文本返回 `text/plain; charset=utf-16`。请从文件开头读取字节序标记，连续读取时保留解码状态。服务器按字节返回范围，不会在下一段补上标记或把边界移到完整字符处。

扩展名为 `.mp4` 的文件也可能返回 `video/quicktime`。如果播放器不支持其中的编码，可以通过同一节点的 `/content` 下载原件。

预览不会自动缩小图片、转码视频或截断长文本。如果只想看文本开头的 256 KiB，可在 GET 请求中带上 `Range: bytes=0-262143`。继续读取时，把首次响应的强 ETag 放入 `If-Match`。若收到 412，说明内容已变化，请重新获取文件信息。

预览和下载共用[并发名额与带宽](#控制并发和带宽)。HEAD 不占正文名额。分段读取时，每次 GET 单独申请名额，上一段读完并完成清理后，等待下一段期间不占名额。播放器暂停时，已经发出的请求可能还在缓冲。

拖动视频进度条时，旧请求可能尚未结束。账户或匿名名额用满时，新请求会收到 429，实例名额用满或服务繁忙时可能收到 503。服务器不会为预览中断已有下载。等名额释放后再试。

如果同源页面设置了内容安全策略，请确认 `media-src` 允许 `'self'`。保留预览响应自身的安全头，避免把用户上传的文本当成网页执行。

## 永久注销账户

普通成员可以提交 `POST /api/v1/users/me/deletion`。管理员代办时使用 `POST /api/v1/admin/users/{user_id}/deletion`，也可以为已禁用的成员办理。两者都需要操作者自己的当前密码，以及目标资料最新的 ETag（通过 `If-Match` 传递）。管理员账户不能注销。

收到 202 后，该成员的会话已经失效。服务会继续清理未完成的上传、私人空间和私人回收站；已有公共文件和公共回收站条目保留原创建者 ID。管理员可用 `GET /api/v1/admin/users/{user_id}/deletion` 查询进度。如果提交时连接中断，也可通过这个地址核实结果。清理完成后，同一登录名可以注册成新账户。

管理员换设备或重新登录后，可用 `GET /api/v1/admin/user-deletions` 查找已有任务。批量代办使用 `POST /api/v1/admin/user-deletions/batch`，一次提交管理员密码，每个目标分别携带自己的 ETag。收到 200 后逐项查看回执，只有带受理快照的成功项确认开始清理。

如果查询返回 `BLOCKED`，先看 `reason`。`STORAGE_UNAVAILABLE` 表示遇到了存储故障，服务会延后重试；`INTEGRITY_ERROR` 表示清理时发现数据矛盾，服务会保留现场。管理员可停机执行 `anof fsck` 检查，排障后重新启动，服务会复核原阶段。

注销不改写已有备份。恢复注销前的备份会还原当时的账户；恢复清理中的备份后，启动服务会继续该任务。[HTTP 接口说明](../api/openapi.yaml)

## 日志和常见问题

ANOF 的日志由 journald 收集，用 `journalctl -u anof` 查看。日志包含事件和请求 ID，不记录密码、令牌或请求正文。

nginx 模板的访问日志位于 `/var/log/anof/nginx/access.log`，记录方法、状态、字节数和耗时。由于 nginx
原生错误日志可能包含请求中的敏感内容，模板关闭了该站点的错误日志。排障时先查看访问日志、ANOF 日志和 `nginx -t` 的结果。

[logrotate 示例](logrotate/anof-nginx)可安装到 `/etc/logrotate.d/`，使用前核对 nginx 用户、组和 PID 路径。它每日轮转、保留 7
份，并在轮转任务执行时检查 32 MiB 大小。journald 的空间和保留时间由主机配置管理。

| 问题                        | 可以先检查什么                                             |
|-----------------------------|------------------------------------------------------------|
| 登录返回 401 `INVALID_CREDENTIALS` | 核对登录名和密码。即使账户已禁用，密码错误时也只会收到这个提示 |
| 登录返回 403 `ACCOUNT_DISABLED` | 密码已通过验证，请联系管理员重新启用账户 |
| 邀请或分享密钥检查失败 | 核对 `.anof/invite.key`、`.anof/share.key` 是否为本实例的原文件，由服务账户持有且权限为 `0600`。即使没有记录也不要自行换钥 |
| 端口已占用                  | 查看哪个进程使用了监听端口，调整 ANOF 与 nginx 的对应配置  |
| 实例锁冲突                  | 是否还有 ANOF 或维护命令运行；等待它退出，不删除锁文件     |
| 浏览器返回 Origin/CSRF 错误 | 服务地址、Host、可信代理设置是否一致                       |
| nginx 返回 502/503          | ANOF 是否启动成功、后端地址是否正确、是否正在过载          |
| 空间不足或返回 507          | 内容预算、磁盘余量，以及日志、临时上传和备份的占用         |
| 检查或恢复失败              | 保留报告和原目录，按具体错误处理，不手工删除内容文件来修账 |

更换程序或迁移服务器时，另请阅读[更新程序与数据格式](RELEASE.md)。
