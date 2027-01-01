# 账户注销持久化

[openSqliteAccountDeletionStore](SqliteMetadataStore.h) 打开已引导的数据库，返回 [AccountDeletionStore](../../../application/ports/AccountDeletionStore.h)。Store 拥有一个连接；注销、Browse、Drive 和基础读写视图共用单活动事务标记。连接和借用的仓储只在所属元数据线程使用，只读快照不能转换为可写仓储。

应用在事务外验证密码，在最终写事务内重新检查操作者会话、角色、目标资料版本和密码快照，然后调用 `deletions().accept()`。该操作将普通目标置为 DELETING，禁用并推进 epoch/revision，撤销全部会话和[所属分享](CONTRACTS.md#分享范围与生命周期)，同时写入按用户 ID 唯一的任务和受理审计。资料查询、密码查询、人数统计及展示列表只包含在册用户。登录名在完成前仍受唯一约束保护。

## 管理员任务列表

应用在每页的 `beginDeletionListingRead()` 快照中验证管理员会话、读取实例 ID，并核对游标绑定的实例、操作者、状态筛选及页大小，然后调用 `listDeletions`。改变筛选或页大小时从首页重新读取。SQLite 在一条查询中按原用户 ID 关联任务与登录名，覆盖本人注销和管理员代办。完成后登录名为空，同名重新注册仍使用新的用户 ID。[账户用例](../../../application/identity/AccountService.cc)

列表按受理时间降序、同一时间内用户 ID 升序排列。无筛选时使用 `deletion_listing`，按任务状态筛选时使用 `deletion_state_listing`。续页分别读取同一受理时间内 ID 更大的记录和更早的记录，合并后多读一项判断是否还有下一页。候选行预算包括这项探测，指令数或时间超限也会使整页返回 `QueryLimitExceeded`。阶段推进只改变任务快照，各页重新读取时状态可能变化。

## 阶段推进

任务更新按用户 ID 和任务 revision 比较；任务版本与账户资料版本不同。陈旧条件或不适用阶段返回 PreconditionFailed，仓储失败使所属事务不能提交。任务时间不倒退。

- `unfinished()` 按用户 ID seek，包含受阻任务；`transferResponsibilities()` 按上传 ID seek，涵盖两个空间的非终态和 cleanup_pending 记录。两者有页大小限制，不使用 OFFSET。
- 文件责任解除后，[注销清理](../../../application/identity/AccountDeletionCleanup.cc)通过 `forgetDeletedByUser` 分批移除该账户的[上传防重证据](CONTRACTS.md#删除上传历史)，无需等待保留期结束。证据未清时不能离开传输阶段。
- `finishTransfers()` 要求目标无持久上传责任、逻辑与贡献预留已清，并在离开传输阶段时核对共享物理及节点预留。有非终态上传或待清理上传时返回 `UploadBusy`。上传责任已清而目标额度仍有预留，或共享预留与实际上传不符时，返回 `IntegrityError`。恢复 TRANSFERS 任务时也核对共享预留，账目一致后才可恢复处理尚存的上传责任。文件是否已删除、worker 是否退休由应用在事务外核实。仓储不把取消请求当成文件清理完成。
- `purgePrivateBatch()` 删除一个完整私有回收站条目，或至多 1000 个活动节点。活动节点按子先父后处理；保留私有根到末批。节点删除、父 revision、上传结果删除证据、空间与全局节点计量、最后 Blob 引用时间和任务进度同事务写入。公共树和公共贡献不随私有清理删除。
- `finalize()` 再检查仅剩私有根且 used 为零字节、一个节点，然后原子移除根、活动空间和额度，扣除最后一个节点，清空登录名、原显示名及密码哈希，并写完成状态和完成审计。历史用户 ID、历史空间 ID、公共贡献、未主动删除的终态上传和已失效的分享历史保留各自引用和保留期。
- `block()` 保留阶段和稳定原因；`resume()` 检查条件版本、持久证据及账目后继续同一阶段。它不修复损坏，不跳过未结清责任。维护上下文和文件取消状态均不由任务持有。

SQL 事务不跨文件删除、密码计算或 worker 等待。已有本地文件适配器继续提供目录相对 no-follow 访问、实例锁、删除和同步；注销仓储没有增加绕过这些约束的路径接口。

[保存分享内容](CONTRACTS.md#保存分享内容)在接收者个人空间建立独立节点。注销分享者会使原分享失效并清理其私有树，接收者的节点继续引用原 Blob。即使源节点全部删除，只要副本仍在，就不能标记该对象无引用或释放物理计费。[副本存续测试](tests/SqliteContent_unittest.cc)在明文和加密实例中完成注销后重开数据库，核对 GC 候选并读回原文。

## 格式与恢复

注销任务与内容证据共用[当前 schema](CONTRACTS.md#打开连接与校验结构)。传输阶段核对共享物理预留时，按每项上传的[内容预留量](CONTRACTS.md#上传与物理计量)汇总，不能用原文长度代替。终态仍待清理的上传也保留物理责任。

`users.lifecycle` 区分在册、注销中和已注销。`space_identities` 保存永久空间 ID，`spaces` 只保存有活动根和额度的空间。上传历史、目录和身份审计的空间外键引用永久 ID；节点、回收站和空间额度仍引用活动空间。历史 ID 禁止复用或删除。

启动及 FSCK 的完整检查遍历注销中账户的私有活动树。普通事务提交和私有树清理批次不调用这项遍历。任务写入依目标 ID、账户生命周期、任务版本、状态与阶段判断。检测到账目矛盾后，可在新事务记录 BLOCKED / INTEGRITY_ERROR；重新打开注销 Store 可查询该任务，完整检查仍报告损坏，resume 须复核账目。FSCK 使用该校验和现有账目核对；合法的注销中间状态不属于未完成的离线 maintenance_runs。缺任务、可登录历史身份、缺根和已推进阶段仍有传输责任均作为完整性错误处理。

备份保留注销任务与历史身份。仅在副本中清除会话、邀请、上传及防重证据，移除分享凭据并重算账目；恢复后的 TRANSFERS 阶段根据实际空集合推进，不使用源实例的旧计数重复扣账。完成前后的同格式副本分别保留当时的账户状态。物理 GC 和 UNAVAILABLE/隔离证据的处置仍遵循[维护契约](MAINTENANCE.md)。

账户进入注销生命周期时，数据库触发器在同一事务中清除该用户 ID 的传输策略。已有审计继续关联原 ID。从注销受理起，管理员按原 ID 查询[成员安全记录](ACTIVITY.md#查询范围与分页)时，登录事件保留认证方式，隐藏地址和客户端信息。注销完成事件的操作者为系统。同名新账户使用新 ID，按当前默认值解析策略。[策略定义](schema/current.sql) · [同名账户回归](tests/SqliteTestDeletionListingBackend.cc)

提交返回 CommitOutcomeUnknown 后，应销毁旧 Store、重新打开连接，通过 `findTask()`、`lifecycle()` 及相关资源责任确认效果，不能重放 accept 或扣账。最终任务永久按原用户 ID 查询；审计按现有保留策略清理，任务不依赖审计行长期存在。

[列表共享用例](../../../../tests/persistence_contract/DeletionListingContract_unittest.cc)验证同一受理时间的跨页顺序、状态筛选和登录名复用。[SQLite 列表测试](tests/SqliteTestDeletionListingBackend.cc)检查两类索引的首页与续页查询计划、快照期间的阶段变化和预算超限。

局部测试见 [SqliteAccountDeletion_unittest.cc](tests/SqliteAccountDeletion_unittest.cc)，共享测试后端见 [SqliteTestAccountDeletionBackend.cc](tests/SqliteTestAccountDeletionBackend.cc)。局部测试覆盖事务和数据库副本。[真实进程测试](../../../../tests/deployment/account_deletion.py)覆盖受理后重启、从注销前和清理中的备份恢复、同名重新注册以及公共节点的历史归属。
