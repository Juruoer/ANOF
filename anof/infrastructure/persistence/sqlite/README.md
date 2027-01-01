# SQLite 元数据适配器

SQLite 保存账户、空间、节点、上传、分享和维护记录。本目录把应用的类型化端口映射到 SQL，并保证一次业务写入中的计费与审计共用事务。内容文件由本地存储适配器处理，数据库连接不会替调用者发布或删除文件。

例如上传完成时，应用先在事务中记录发布意图并提交，再在事务外验证和发布文件，最后开启新事务插入 Blob、建立文件节点、结算预留额度并写审计。最后一次提交结果未知时，调用者必须关闭旧 Store，用新连接读取持久状态，才能决定继续哪一步。这个过程的数据库规则见[事务与仓储契约](CONTRACTS.md)，文件规则见[本地文件契约](../../storage/local/CONTRACTS.md)。

## 接入入口

生产入口是 [openSqliteContentStore](SqliteContent.h)。[元数据线程](../../../runtime/InstanceIdentity.cc)用同一实例的 lease 和内容保护对象打开或重开连接，并单独打开 [审计保留连接](SqliteAuditRetention.h)。工厂核对绑定、已引导状态、账目、邀请与分享密钥。返回的 `DeletionListingStore` 同时提供身份、空间、上传、Drive、Browse 和注销事务。分享读写直接借用同一快照或事务。单独按路径打开的[仓储工厂](SqliteMetadataStore.h)不负责持锁或加载密钥，不能替代服务启动流程。

Store 独占连接，快照和事务借用 Store；这些对象都在所属元数据线程使用，先销毁快照或事务，再销毁 Store。一次只能有一个活动读写作用域。仓储返回自有值，不向调用者暴露 SQLite 行缓冲区或 SQL。

| 阅读目的 | 入口 |
|---|---|
| 连接设置、读快照、提交失败和仓储条件更新 | [事务与仓储契约](CONTRACTS.md) |
| 本人登录列表、撤销和到期清理 | [会话契约](CONTRACTS.md#登录会话的查询与撤销) · [会话仓储](SqliteSessionRepository.cc) · [事务与维护测试](tests/SqliteSessionManagement_unittest.cc) |
| 登录来源、失败采样和跨表分页 | [安全记录与管理审计](ACTIVITY.md) · [查询实现](SqliteActivity.cc) |
| 引用节省量、加密开销和预留核对 | [存储组成](ACTIVITY.md#存储组成) · [统计实现](SqliteComposition.cc) |
| 邀请回看、删除与注册消费 | [邀请历史与审计](CONTRACTS.md#邀请历史与审计) · [维护校验](internal/InviteEvidence.cc) |
| 账户传输策略的版本与审计、整树复制的计费与提交 | [传输策略与目录复制](CONTRACTS.md#传输策略与目录复制) · [SQLite 共享契约工厂及故障测试](tests/SqliteTestTransferPolicyBackend.cc) |
| 默认配额、过时标签和审计 | [默认配额与设置版本](CONTRACTS.md#默认配额与设置版本) · [管理资源测试](tests/SqliteTestAdminResourceBackend.cc) |
| 分享保存的逐项提交、子树预算与副本存续 | [保存分享内容](CONTRACTS.md#保存分享内容) · [活动树读取预算](CONTRACTS.md#活动树读取预算) · [跨账户测试](tests/SqliteContent_unittest.cc) |
| 分享范围、失效、名额与回看 | [分享范围与生命周期](CONTRACTS.md#分享范围与生命周期) · [分享测试](tests/SqliteShare_unittest.cc) |
| 上传删除、残行与原键复用 | [删除上传历史](CONTRACTS.md#删除上传历史) · [删除测试](tests/SqliteHistoryDeletion_unittest.cc) |
| 上传名称、登记容量、到期与历史清理 | [上传与物理计量](CONTRACTS.md#上传与物理计量) · [上传仓储](SqliteUploadRepository.cc) |
| 内容归属、版本页与磁盘线程读取 | [内容确认点与只读索引](CONTRACTS.md#内容确认点与只读索引) · [真实文件测试](tests/SqliteContent_unittest.cc) |
| 离线调整用户数、检查副本、修复证据、备份及审计保留 | [离线维护](MAINTENANCE.md) |
| 创建数据库、引导和普通启动 | [实例启动契约](../../InstanceStartupContract.md) |
| 当前表、索引、触发器及结构校验 | [建库定义与验证](CONTRACTS.md#打开连接与校验结构) · [SqliteSchema](SqliteSchema.cc) |
| 应用如何组合这些端口 | [应用端口说明](../../../application/ports/README.md) |

## 修改时检查什么

[局部测试目录](tests/CMakeLists.txt)覆盖连接与 WAL、约束、仓储条件更新、快照、配额与审计原子性、文件初始化以及维护故障。共享契约通过真实 SQLite 后端工厂运行；[Drive 工厂](tests/SqliteTestDriveBackend.h)与[Transfer 工厂](tests/SqliteTestTransferBackend.cc)负责构造合法种子，不在生产仓储中绕过契约。

维护和传输测试保留提交未知、取消、故障 VFS 与文件证据等边界；根侧用例测试不能替代这些故障检查。构建和执行入口统一见 [BUILDING](../../../../BUILDING.md#测试)，不在这里维护通过数量或重复构建配置。

展示查询、上传历史过滤和删除时路径见 [Browse 适配](BROWSE.md)。删除时的历史路径必须与回收站条目一起写入。

管理员注销任务分页使用受理时间和原用户 ID，后台扫描按用户 ID 查找未完成任务。两者的读取条件见[账户注销持久化](ACCOUNT-DELETION.md)。
