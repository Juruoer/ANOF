# 实例配置

配置适配器把 `config.toml` 读成自有的 `InstanceConfiguration`。[普通启动](../../runtime/InstanceInitialization.cc)先取得实例锁，加载配置，再核对内容模式、实例标记、数据库绑定和密钥。配置解析失败不会打开数据库。

[makeTomlContentConfigurationLoader](TomlInstanceConfiguration.h) 只构造对象。`load(lease)` 借用活动 Linux lease 的 `.anof` 目录描述符，读取固定的 `config.toml`。返回后不保留 lease、文件描述符或 TOML 节点。路径和权限规则见[实例启动契约](../InstanceStartupContract.md#路径和权限)。

## 文件内容和模式

下面是完整的本地开发 HTTP 配置示例，仅使用 Bearer 认证。它用于说明解析格式；初始化命令会写出配置，无需手工创建实例文件。部署 HTTPS 入口时使用[部署说明](../../../deploy/README.md)中的配置流程。

```toml
listen_address = "127.0.0.1"
port = 8080
development_http = true
metadata_queue = 256
http_in_flight = 128
shutdown_grace_seconds = 30
disk_safety_min_bytes = 1073741824
disk_safety_percent = 5
web_enabled = false
public_origin = ""
trusted_proxies = []
audit_retention_days = 90
audit_batch_size = 200
max_concurrent_uploads_total = 5
default_concurrent_uploads = 2
default_concurrent_downloads = 4
default_upload_rate_kib_s = 0
default_download_rate_kib_s = 0
max_active_uploads_per_user = 128
max_active_uploads_total = 0
max_upload_records_per_user = 0
max_upload_records_total = 0
upload_idle_timeout_days = 7
upload_max_lifetime_days = 30
upload_history_retention_days = 7
upload_scan_batch_size = 64
upload_history_prune_batch_size = 100
max_concurrent_downloads_total = 8
max_upload_rate_kib_s_total = 0
max_download_rate_kib_s_total = 0

[sessions]
lifetime_days = 7
max_active_per_user = 32

[sharing]
default_expiration_days = 7
max_expiration_days = 365
max_active_shares_per_user = 1000
max_active_shares_total = 10000
share_history_retention_days = 30
access_session_lifetime_minutes = 120
max_concurrent_anonymous_downloads = 3
max_anonymous_download_rate_kib_s = 1024

[content]
mode = "plain"
```

完整配置有 30 个顶层标量或数组和三个表。先写顶层字段，再写 `[sessions]`、`[sharing]` 和 `[content]`，避免把顶层字段误写进表内。默认值来自 [InstanceConfiguration](../../application/ports/InstancePreparation.h)，最终校验见 [validateInstanceConfiguration](../../application/maintenance/PrepareInstance.cc)。

| 字段 | 接纳条件 |
|---|---|
| `listen_address` | 字符串，精确为 `127.0.0.1` 或 `::1` |
| `port` | 整数 0～65535；0 表示由系统分配端口 |
| `development_http`、`web_enabled` | 布尔值；开发模式要求关闭 Cookie 会话 |
| `public_origin` | 开发模式为空；HTTPS 代理模式要求规范 HTTPS origin |
| `trusted_proxies` | 开发模式为空；HTTPS 代理模式要求一至两个不重复的精确回环地址 |
| `metadata_queue`、`http_in_flight` | 分别为整数 1～256、1～128 |
| `max_concurrent_uploads_total`、`max_concurrent_downloads_total` | 全实例分别允许的上传 PATCH 数和下载正文流数，各为整数 1～16 |
| `default_concurrent_uploads`、`default_concurrent_downloads` | 每账户分方向的并发默认值，各为整数 1～16 |
| `max_upload_rate_kib_s_total`、`max_download_rate_kib_s_total` | 实例分方向总速率，整数 0～1048576 KiB/s，0 表示该方向无实例限速 |
| `max_active_uploads_per_user`、`max_active_uploads_total` | 账户活动上传上限 1～100000，实例活动上传上限 0～100000，0 表示不限 |
| `max_upload_records_per_user`、`max_upload_records_total` | 账户、实例的全部上传记录上限，各为整数 0～2147483647，0 表示不限 |
| `upload_idle_timeout_days`、`upload_max_lifetime_days`、`upload_history_retention_days` | 空闲期、最长寿命、终态历史保留期，各为整数 1～3650 天，空闲期不得超过最长寿命 |
| `upload_scan_batch_size`、`upload_history_prune_batch_size` | 后台巡检每页条数、历史清理每批条数，各为整数 1～200 |
| `default_upload_rate_kib_s`、`default_download_rate_kib_s` | 每账户分方向的启动速率默认值，单位 KiB/s，范围 0～1048576，0 表示不限速 |
| `shutdown_grace_seconds` | 有限整数或浮点数，0～30 秒 |
| `disk_safety_min_bytes`、`disk_safety_percent` | 分别为整数 0～INT64_MAX、0～100 |
| `audit_retention_days`、`audit_batch_size` | 分别为整数 7～3650 天、1～1000 条 |

HTTPS 代理模式即使未启用 Cookie 会话，也必须提供 origin 和可信代理。origin 不含路径、用户信息、查询或片段，使用小写 DNS、规范 IP 和省略默认 443 端口的形式；规则由 [PublicOrigin](../../domain/identity/PublicOrigin.h) 定义。这里只校验配置，请求来源、Cookie 和 CSRF 由 HTTP 入口执行检查。

默认每账户可登记 128 条活动上传，实例活动数和两级记录总数均不限。登记成功后，空闲期和绝对截止时间随记录保存。进入终态时按当时的保留期确定最早清理时间。修改配置不会重算已经写入的期限。[上传配置](../../domain/transfer/UploadSettings.h) · [登记与清理](../persistence/sqlite/CONTRACTS.md#上传与物理计量)

### 审计保留

`audit_retention_days` 默认 90 天，决定[安全记录与管理审计](../persistence/sqlite/ACTIVITY.md#查询范围与分页)每页可见的最早时间和后台清理界线。`audit_batch_size` 默认 200 条，是[十张审计表合计的单批删除上限](../persistence/sqlite/MAINTENANCE.md#审计与完成运行保留)。延长保留期可能让尚未清理的记录重新可见，已经删除的记录无法找回。

### 登录会话

`[sessions]` 控制账户登录。Cookie 与 Bearer 共用每账户名额。分享访问凭据的期限由[分享设置](#分享设置)控制，邀请期限也单独计算。

| 字段 | 默认值 | 整数范围 | 生效方式 |
|---|---:|---:|---|
| `lifetime_days` | 7 | 1～365 | 签发时按 UTC 加上指定天数，每天 86400 秒。请求不会续期 |
| `max_active_per_user` | 32 | 1～128 | 新登录时检查，已满返回 `SessionLimitReached`，保留已有登录 |

[会话策略](../../domain/identity/SessionSettings.h)在启动时加载。[config show](../../../apps/anof/OfflineCommands.cc) 的 `sessions` 对象显示生效值。重启后已签发会话的到期时间不变。例如把上限从 32 调为 5 时，原有的 8 条有效登录仍会全部列出。只有[撤销或到期](../persistence/sqlite/CONTRACTS.md#登录会话的查询与撤销)使有效数降到 5 以下，才可再次登录。

### 传输并发与速率

上传 PATCH 和下载正文分别接纳。[预览](../storage/local/CONTRACTS.md#预览与范围读取)和附件下载共用下载方向的名额与带宽。初始化写出下列默认值。管理员显式配置的值在重启后保留，例如实例、账户和匿名池分别设为 5、2、2 时仍按这三个值加载。

| 作用范围 | 上传 PATCH | 下载及预览正文 |
|---|---:|---:|
| 全实例 | 5 | 8 |
| 每个登录账户 | 2 | 4 |
| 全部匿名分享访客共用 | 不适用 | 3 |

登录访客跨设备使用本人的账户额度。匿名访客跨分享链接共用一个池，默认合计 1024 KiB/s。两类请求都计入实例用量，不向分享者另扣名额。匿名池不预留实例名额。每个活动 GET 正文流各占一个名额，HEAD 只执行有界任务，不占正文名额。切换范围时，尚未清理的旧请求仍可能占位。

账户并发优先使用对应方向的在线覆盖，未设置时继承 TOML 默认值，实际并发受实例同方向上限约束。账户速率按账户覆盖、实例在线默认、TOML 默认依次取值。每个方向还要满足 TOML 的实例总速率，账户不限速时仍受实例限速约束。[策略解析](../../domain/transfer/TransferPolicySettings.h) · [在线策略](../persistence/sqlite/CONTRACTS.md#传输策略与目录复制)

管理员查询实例传输限制时，读取的是[服务启动时](../../runtime/InstanceServer.cc)从配置生成的[只读快照](../../domain/transfer/InstanceTransferLimits.h)。快照包含实例总速率和并发上限、账户默认并发、上传登记与记录上限及期限。账户默认并发保留配置原值，即使它高于实例上限。快照不包含账户速率、在线覆盖、实时计数或巡检参数。

### 分享设置

`[sharing]` 的八项均为正整数，示例使用[领域默认值](../../domain/sharing/SharingSettings.h)。管理员概况的 `sharing_limits` 展示前六项，`transfer_limits` 展示最后两项。

| 字段 | 范围及作用 |
|---|---|
| `default_expiration_days`、`max_expiration_days` | 各 1～3650 天，默认期限不得超过最长期限 |
| `max_active_shares_per_user`、`max_active_shares_total` | 每人 1～100000 条，全实例 1～1000000 条，两项都须有余量 |
| `share_history_retention_days` | 失效后保留 1～3650 天 |
| `access_session_lifetime_minutes` | 访问资格最长 1～10080 分钟，同时受分享到期时间限制 |
| `max_concurrent_anonymous_downloads` | 所有匿名下载共用 1～16 条正文流 |
| `max_anonymous_download_rate_kib_s` | 匿名下载合计 1～1048576 KiB/s，不能用 0 关闭限速 |

匿名下载与实例限制的关系见[传输并发与速率](#传输并发与速率)。收紧分享名额只影响新建，修改有效期不会改写已经签发的链接。实际计数见[分享仓储](../persistence/sqlite/CONTRACTS.md#分享范围与生命周期)。

### 不同来源的配置要求

[解析器](internal/ConfigurationText.cc)按配置来源决定能否补默认值。所有来源都要验证键名、类型、范围和字段组合。

| 来源 | 完整性要求 |
|---|---|
| 已发布实例的 `config.toml` | 启动和持锁核对内容绑定均要求显式 `[content]`。`[sessions]` 和 `[sharing]` 可分别省略整表或部分字段，缺项按默认值读取，不回写原文件 |
| `restore --config` 指定的替代配置 | 仅 `[sessions]` 和 `[sharing]` 可省略或部分提供，恢复目标写出完整配置 |
| 初始化续作、封存的备份配置、待发布的恢复副本 | 要求完整配置，会话表的两项和分享表的八项都必须写出 |

内容预算存于 SQLite，`content_budget_bytes` 不是 TOML 键。

### 内容模式

明文表中只允许 `mode = "plain"`。加密实例使用下面的配置片段，`key_file` 指向实例外的[内容主密钥](../crypto/CONTRACTS.md#内容密钥与身份)。

```toml
[content]
mode = "xchacha20poly1305-v1"
key_file = "/etc/anof/keys/content.key"
```

加密模式必须且只能提供 `mode` 和 `key_file`。密钥路径须为规范绝对路径，少于 4096 字节，不含重复分隔符或控制字符。解析器检查字段及路径形状，打开密钥和核对标识由密钥仓储完成。改写 TOML 不能转换已有实例的内容模式或更换密钥。

## 读取和错误处理

读取最多 65536 字节，先检查大小，以最多 4096 字节一批读取，并在结束后复查大小；达到上限只再探测一个字节。短读继续、EINTR 重试，读取期间增长到超限同样拒绝。文件句柄由局部 RAII 对象关闭，不释放调用方的实例锁。这些检查不提供文件快照：持锁期间改配置的程序也必须遵守同一锁协议。

toml++ 负责语法、UTF-8、重复定义与整数溢出检查。适配器按精确类型取值，不把字符串、布尔或浮点隐式转成整数；NaN、Infinity、未知键和不符合字段类型的嵌套结构均拒绝。`trusted_proxies` 是唯一接受数组的字段，只允许字符串元素。标准 TOML 注释、引号键、整数下划线及进制表示可以使用。没有环境变量替换、include、配置搜索路径或默认值写回。

| 失败 | 返回结果 |
|---|---|
| 语法、类型、模式组合、范围或 64 KiB 上限不合法 | `InvalidArgument` |
| lease 不属于此 Linux 适配器 | `InvalidArgument` |
| 必需文件缺失 | `NotFound` |
| 类型、权限、所有权、硬链接或打开前后文件身份不符 | `IntegrityError` |
| 分配失败、未分类的读取故障 | `InternalError` |

错误只包含稳定分类，不传播 parser 的原始诊断或配置内容。直接调用 loader 失败后锁仍由调用者持有，启动失败时由外层准备流程释放 lease。

## 初始化和恢复写入

[ConfigurationText](internal/ConfigurationText.h) 共用解析、校验和序列化。序列化写出完整配置，使用固定数值 locale 和可往返的 double 精度。新实例的配置由初始化 lease 发布，重开 pending 不能以默认值补齐半成品。

恢复使用 [loadExplicitContentConfiguration](TomlInstanceConfiguration.h) 读取独立配置。路径必须是规范绝对路径，父目录受控，文件满足私有普通文件规则，仍限制 64 KiB。恢复从目标配置取得监听地址、origin、代理和会话策略。省略会话设置时使用默认值，恢复后的用户须重新登录。内容模式须与备份一致，加密实例可以指定新的密钥文件路径，但文件必须包含原密钥。

## 修改时检查什么

[配置测试](tests/InstanceConfiguration_unittest.cc) 对比不同来源的会话和分享缺项规则，覆盖字段、精确类型、模式组合、大小边界、短读/增长/EINTR/EIO、危险文件、描述符清理和锁寿命。[内容测试](../persistence/sqlite/tests/SqliteContent_unittest.cc)核对生成的 TOML、初始化续作和重新取锁后的下载并发配置。配置完整序列化与初始化重开还由[初始化文件测试](../system/tests/InstanceInitializer_unittest.cc)覆盖；启动短路顺序见[准备流程测试](../persistence/sqlite/tests/InstancePreparation_unittest.cc)。测试注册入口是 [CMakeLists.txt](tests/CMakeLists.txt)，统一运行方法见 [BUILDING](../../../BUILDING.md#测试)。
