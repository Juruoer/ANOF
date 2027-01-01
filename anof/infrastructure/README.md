# 基础设施适配器

infrastructure 把应用端口接到 SQLite、本地文件系统和 libsodium。应用通过类型化仓储读写元数据，通过文件端口处理内容；SQL、文件描述符和第三方库细节留在这里。服务线程和离线命令的装配由 [runtime](../runtime/README.md) 负责。

一次上传会跨越两种持久化介质。元数据线程先检查名称和额度，在同一事务中登记上传、内容身份和预留。磁盘线程写入并同步数据后，元数据线程再提交确认偏移和块版本。请求完成或文件写入成功都不能代替这次提交。发生中断时，从 SQLite 的确认点判断应保留哪些字节。

## 从哪里开始

| 要接入或修改的行为 | 阅读入口 |
|---|---|
| 连接、快照、目录和账户仓储 | [SQLite](persistence/sqlite/README.md)；详细规则见[事务与仓储](persistence/sqlite/CONTRACTS.md) |
| 成员默认配额、设置版本及审计 | [默认配额与设置版本](persistence/sqlite/CONTRACTS.md#默认配额与设置版本) |
| 上传重名、期限与历史删除 | [上传与物理计量](persistence/sqlite/CONTRACTS.md#上传与物理计量) |
| 内容密钥、加密块与中断恢复 | [内容密钥与身份](crypto/CONTRACTS.md#内容密钥与身份) · [文件确认与恢复](storage/local/CONTRACTS.md#确认一次-patch) |
| 停机查询或调整最大用户数 | [离线调整用户数上限](persistence/sqlite/MAINTENANCE.md#离线调整用户数上限) |
| 账户传输策略和跨空间目录复制 | [SQLite 传输策略与目录复制](persistence/sqlite/CONTRACTS.md#传输策略与目录复制)及[启动配置](config/README.md#文件内容和模式) |
| 批量操作的逐项提交与失败处理 | [批量写入的事务边界](persistence/sqlite/CONTRACTS.md#批量写入的事务边界) |
| 登录验密与账户状态复核 | [身份与账户更新](persistence/sqlite/CONTRACTS.md#身份与账户更新) · [密码验证](crypto/README.md) |
| 登录期限、有效会话列表及撤销 | [会话设置](config/README.md#登录会话) · [会话仓储与审计](persistence/sqlite/CONTRACTS.md#登录会话的查询与撤销) |
| 登录来源、安全记录和管理审计 | [事件写入与分页](persistence/sqlite/ACTIVITY.md) · [保留与清理](persistence/sqlite/MAINTENANCE.md#审计与完成运行保留) |
| 存储组成、引用节省量和上传进度 | [同一快照内的统计口径](persistence/sqlite/ACTIVITY.md#存储组成) |
| 邀请密钥、回看与删除 | [认证加密](crypto/CONTRACTS.md#邀请码的认证加密)、[邀请历史与审计](persistence/sqlite/CONTRACTS.md#邀请历史与审计) |
| 分享来源、保存到个人空间与副本计费 | [分享范围与生命周期](persistence/sqlite/CONTRACTS.md#分享范围与生命周期) · [保存分享内容](persistence/sqlite/CONTRACTS.md#保存分享内容) |
| 预览探测、范围读取与下载名额 | [预览与范围读取](storage/local/CONTRACTS.md#预览与范围读取) · [传输并发与速率](config/README.md#传输并发与速率) |
| 分享创建、匿名访问范围和恢复后的历史 | [分享仓储](persistence/sqlite/CONTRACTS.md#分享范围与生命周期) · [分享配置](config/README.md#分享设置) · [分享凭据](crypto/CONTRACTS.md#分享凭据) |
| 账户注销受理、管理员任务分页、分批清理和任务恢复 | [账户注销持久化](persistence/sqlite/ACCOUNT-DELETION.md) |
| 实例创建、锁、路径权限和启动检查 | [实例启动契约](InstanceStartupContract.md)；系统工厂见 [system](system/README.md) |
| TOML 读取、初始化及恢复配置 | [config](config/README.md) |
| 密码、凭据摘要、请求 ID 和随机实体 ID | [crypto](crypto/README.md) |
| 上传分块、内容发布与文件证据 | [本地存储](storage/local/README.md) |
| 离线检查、修复、备份和恢复的数据库部分 | [SQLite 离线维护](persistence/sqlite/MAINTENANCE.md)，配合[维护文件协议](storage/local/CONTRACTS.md#离线维护文件) |

## 装配和资源寿命

工厂位于 `anof::infrastructure::{sqlite,system,config,crypto,storage}`，返回类型化端口的独占对象。先检查构造结果，再将对象交给使用它的线程；成功创建一个适配器并不意味着实例已经可以监听请求。

[prepareContentInstance](../runtime/InstanceInitialization.cc) 取得实例锁，读取配置，核对内容绑定和密钥，再验证数据库及邀请、分享密钥绑定。明文实例也携带 `ContentProtection`。成功后 runtime 持有锁、配置和保护对象，完成上传恢复和对账后才允许监听。[资源装配](../runtime/InstanceIdentity.cc)为元数据线程打开业务 Store 和审计保留连接，为每个磁盘线程分别打开文件仓储、只读内容索引和磁盘工具。所有任务、回调和借用对象退出后，先销毁保护对象，再释放实例锁。

Store、快照和事务在所属元数据线程构造、使用和销毁；文件操作在磁盘线程同步执行。密码计算在密码线程或离线流程中完成，计算前结束数据库快照。密码验证的接纳预算需要与 SQLite 读取密码编码的预算一致。请求 ID provider 在启动时创建并由实例复用，销毁前等待所有使用者退出。

`CommitOutcomeUnknown` 表示数据库可能已提交；文件的未知效果表示磁盘状态需要重新核验。二者都不能解释为已经回滚。调用方应先读取权威证据，再决定如何继续。具体事务和文件恢复规则分别在上表的详细文档中说明。

## 构建和查找测试

消费者链接 `anof_infrastructure`，不要复制静态库文件或硬编码本机库路径。公开工厂头使用应用端口和标准库类型；SQLite、libsodium、toml++、JSON 的链接依赖由 [CMake 目标](persistence/sqlite/CMakeLists.txt) 及各子目录传递。依赖选择和构建命令统一见根目录 [BUILDING](../../BUILDING.md)，测试入口见[测试说明](../../tests/README.md)。

模块测试按配置、密码学、系统、SQLite 和本地文件分布。SQLite 还通过工厂运行根侧的共享后端契约；同名业务的局部故障测试与共享契约关注不同边界。各子目录提供测试源码导航，不在说明中维护易过期的通过数量。小文件、故障注入和进程退出测试不能证明物理掉电耐久性或大文件吞吐。
