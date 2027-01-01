# 本地命令参考

## 创建实例与完成中断的初始化

新实例目录须已存在、为空、归运行用户所有且权限为 0700，路径不能包含符号链接或 `..`。下面创建一个本机开发实例，配置 HTTPS
服务请按[部署说明](../../deploy/README.md)继续：

```sh
mkdir -m 700 /absolute/path/to/instance
anof init --root /absolute/path/to/instance \
  --admin-login admin --admin-display-name Administrator --development-http \
  --content-budget-bytes 10737418240 \
  --private-bytes 10737418240 --private-nodes 10000 \
  --public-bytes 10737418240 --public-nodes 10000 \
  --contribution-bytes 10737418240 --contribution-nodes 10000
```

默认以明文存储内容。启用加密时，给 `init` 添加 `--content-key-file PATH`，传入外部密钥文件的规范绝对路径。
文件必须是运行账户所有的 32 字节原始随机数据，权限为 0400 或 0600，仅一个硬链接。路径不能经过符号链接，祖先目录只能由 root 或运行账户拥有，组和其他用户不可写。请把密钥放在实例、工作目录、备份、暂存和恢复目录之外。
`init --finish` 从已落盘的配置读取原密钥。服务启动和离线命令也使用实例配置，不接受命令行或环境变量传入密钥值。

`--content-budget-bytes` 限制实例保留和预留的内容总量，加密时包含封装和索引开销。账户及空间额度按原文长度计量。两者均不预分配磁盘。字节数允许 0～INT64_MAX，初始化节点额度为
1～INT64_MAX；参数使用规范十进制整数。`--max-users` 默认为 10，范围 1～10000，包含管理员。

磁盘安全余量默认至少 1 GiB、比例为 5%，分别由 `--disk-safety-min-bytes` 和 `--disk-safety-percent` 设置，比例范围为
0～100。管理员登录名和显示名、三组额度、内容预算均需提供。

密码从控制终端读取两次，要求 8～64 个字符，仅允许数字、大小写英文字母及 `.:@$!%*#_-~?&^`，不裁剪输入。初始化成功输出 `ANOF_INITIALIZED`
，不会自动登录或启动服务。参数或输入错误退出 2，实例冲突、锁竞争或初始化失败退出 3。

如果数据库引导已经提交，但配置/格式发布尚未完成，可以使用：

```sh
anof init --root /absolute/path/to/instance --finish
```

`--finish` 只能配合 `--root`，它核对原来的 pending 记录和已提交数据，完成发布后清除
pending，不重新设置密码。缺少记录、数据未提交或版本不符会拒绝；完成后不需要再次执行。

## 启动、停止及输出

```sh
anof serve --root /absolute/path/to/instance
```

准备实例和后台资源、完成必要恢复并成功监听后，服务日志包含：

```text
{"event":"ANOF_READY","port":8080,"code":"OK","outcome":"confirmed"}
```

这是一条省略了其他字段的示例；配置 port=0 时记录实际端口。其他诊断也写入日志，不能只把第一行当成就绪通知。持续检查可使用
`/health/ready`。

SIGINT 或 SIGTERM 请求正常停止。服务依次停止接纳、清理 HTTP 和后台工作，再释放实例锁，记录 `ANOF_STOPPING` 和 `ANOF_STOPPED`
。重复信号不会延长 HTTP 宽限，也不会强行中断运行中的事务。文件 I/O 尚未结束时，停止仍可能继续等待。

serve 的退出码为：0 正常停止，2 参数错误，3 实例准备失败，4 资源/服务启动失败，5 服务期间信号处理失败。端口冲突不会自动改端口重试，也不会输出
READY。`stage=dependencies` 表示运行库检查失败，可按[构建说明](../../BUILDING.md)核对依赖。

## 本地运维

本地维护与服务不能同时操作同一实例，先停止服务。路径使用绝对路径，工作目录在实例外；`--json` 放在子命令之前。

| 命令                              | 参数与结果                                                                                                                                        |
|-----------------------------------|---------------------------------------------------------------------------------------------------------------------------------------------------|
| `config show` / `config validate` | `--root DIR`；沿用安全配置读取器，show 返回配置摘要，包括 `sessions` 和 `content_mode`，省略密钥路径。validate 核对配置与实例绑定，不代表服务已就绪                   |
| `users limit show` | `--root DIR`，输出上限 `max_users` 和在册人数 `occupied_users`，包括管理员与禁用账户 |
| `users limit set` | `--root DIR --max-users N`，范围 1～10000，不得低于在册人数。结果另含 `changed`，同值不重复写审计 |
| `admin reset-password`            | `--root DIR`；仅终端两次输入，更新唯一管理员密码、epoch、撤销全部 Session 并同事务记录本地维护审计；无密码参数或环境变量入口                      |
| `fsck`                            | `--root DIR [--full] [--work-dir DIR] [--report FILE]`；默认 Quick，不写源数据库                                                                  |
| `fsck --repair`                   | 上述检查参数加 `--plan-out FILE`；只生成有界可审查计划，不执行修复                                                                                |
| `fsck --apply-plan FILE`          | `--root DIR --confirm-repair --backup-dir NEW_DIR [--work-dir DIR] [--report FILE]`；不能混用 `--full`/`--repair`，先保全原始元数据，再执行并复查 |
| `backup`                          | `--root DIR --output NEW_DIR [--exclude-quarantine] [--work-dir DIR]`；完整哈希检查，排除项明确列出；只在副本移除凭据、上传和不引用内容           |
| `restore`                         | `--backup DIR --root NEW_DIR --config FILE [--work-dir DIR]`；目标目录必须不存在。恢复配置可省略 `[sessions]` 和 `[sharing]` 或其中的字段，详见[数据格式](../../deploy/RELEASE.md#数据格式)                          |

具体备份、恢复和修复示例见[部署说明](../../deploy/README.md)。报告、计划和备份目标使用新路径，避免覆盖已有证据。FSCK 的 JSON
报告是逐行 JSON。首行 `header` 包含报告格式、实例及内容绑定，随后是零条或多条 `finding`，末行 `summary` 给出状态和计数。文本模式显示摘要与报告位置；未指定报告路径时，在外部工作目录生成随机名称。

修复计划最多 10000 项动作、16 MiB；详细 finding 最多 10000 条，每行最多 4096 字节，报告最多 48
MiB。报告不完整或空计划不能作为执行修复的依据。接续同一修复需提供原计划和匹配的完整原始副本，不能换一份副本继续。

备份保留业务 ID、文件、账户密码哈希、审计记录和分享历史。副本中不保留登录会话、邀请、上传任务、上传防重记录和分享凭据。恢复会新建 `.anof/invite.key` 和 `.anof/share.key`，旧邀请码和分享链接在恢复出的实例上无效。原实例不受影响。

恢复加密备份仍需独立保管的原内容密钥。`backup` 输出的 `physical_bytes` 是对象文件的实际字节数，`version_bytes` 是版本索引的计量值，两者不包含整套备份的其他开销。

本地维护退出码：0 成功/健康，2 参数错误，3 已知拒绝，4 检查发现问题或未完成，5 本地 I/O 或已确认操作后的输出失败，6
数据库/文件效果未知，130 未修改源数据的中断。发生未知结果时保留报告中的操作 ID、阶段和现场，先核对，不直接重试发布或清理临时文件。
