# 身份与账户服务

这里处理登录、注册、会话、账户和额度。服务运行在元数据线程，通过仓储读取或修改状态；密码计算交给独立的密码线程。[IdentityService](IdentityService.h) 处理身份与读取，[AccountService](AccountService.h) 处理账户管理，[AdminResourceService](AdminResourceService.h) 处理注册默认额度及管理员资源访问。

## 一次登录如何完成

`prepareLogin` 读取并返回自己持有的密码快照，然后关闭读事务。调用者验证密码后，再调用 `completeLogin`。后者在新事务中复核账户是否启用、密码版本、epoch 和用户 revision，防止计算密码期间发生的修改被忽略。

密码错误、账户不存在或验密期间身份发生变化时返回 `InvalidCredentials`。只有密码正确且复核时仍是同一个禁用账户，才返回 `AccountDisabled`。两种失败都不会创建会话。具体判定见 [LoginPolicy](../../domain/identity/LoginPolicy.h)。

复核成功后，服务检查会话数量，写入 Session 和审计，再返回令牌。Bearer 与 Cookie 合计最多 32 个活跃会话，有效期为七天。只有确认提交成功才返回新令牌；提交结果未知时不会返回秘密或自动重试。

两种会话都要求摘要与凭据模式匹配。Cookie 会话开关、Origin 和 CSRF 仍由 HTTP 入口检查。`cleanupSessions` 每次最多删除 200 条失效会话，调用频率由 runtime 控制。

## 注册与读取

密码哈希准备好后，注册事务读取一份实例设置。人数上限、私有空间额度和个人公共贡献额度都取自这一份设置。事务内还会消费邀请、创建用户及私有空间、写入额度和审计。私有根目录占一个节点。注册完成后仍需登录。

管理员替换默认额度时要带上读取时的实例 ID 和设置版本。离线修改人数上限也会改变这个版本。提交前再次检查管理员会话，如果会话已经过期，额度和审计一起回滚。修改默认值不会调整已注册成员的额度。

[管理员概况](../ports/OverviewDispatcher.h)将元数据、磁盘和传输占用分开取样。`transfer_limits` 与 `sharing_limits` 来自启动配置，在线修改的速率默认值另列在 `transfer_rate_defaults`。查询成员实际继承或覆盖的限制，见[账户传输策略](../transfer/README.md#传输策略)。

单节点读取在同一快照中检查会话、空间和祖先可见性。管理员也不能借此查看其他人的私有节点。目录、用户和邀请的分页及游标校验由 [BrowseService](../browse/README.md) 负责。

`GetMeCommand` 返回用户和实例 ID，二者来自同一次鉴权快照；实例设置缺失时返回 `IntegrityError`。登出仅在确实撤销会话时记录审计，已经失效的凭据仍会被拒绝。

## 管理邀请

管理员创建邀请时，服务先在事务外生成并加密邀请码，再把密文、注册所需的摘要和创建审计一起提交。回看时先用短快照读取邀请，关闭快照后解密，再开写事务复核管理员会话、实例绑定和邀请记录。只有回看审计提交成功才返回原码。如果期间有人用过或撤销了邀请，返回最新元信息。如果邀请已被删除，返回 `NotFound`。

撤销阻止注册，保留使用次数和回看能力。直接删除有效邀请也会阻止后续注册，同时移除摘要和密文。若注册先提交，已创建的账户不受影响。删除与 `invite_deleted` 审计在同一事务中完成，不会额外写一条撤销事件。批量操作按输入顺序逐项提交，遇到提交结果未知时停止。

## 修改账户和密码

账户管理支持本人显示名、管理员用户查询与启禁、空间及公共贡献额度。写命令携带资源种类、ID 和 revision；先鉴权与检查目标，再比较条件。条件过期时，即使新值与旧值相同也返回 `PreconditionFailed`。没有实际变化时，不增加版本、时间或审计记录。

禁用账户会递增 epoch 并撤销其全部会话，再启用不会恢复旧凭据；唯一管理员不能被禁用。额度不能降到已用量与预留量之下。禁用期间，该账户的分享不能访问。重新启用后，未过期、未撤销的链接可以再次使用。账户管理不提供替他人修改登录名、角色或密码的接口。

改密也分成读取、密码计算和最终提交三个阶段。`preparePasswordChange` 返回当前密码快照；调用者验证旧密码并计算新哈希后，`completePasswordChange` 重新检查会话、条件和密码版本，再更新密码并撤销所有会话。旧密码错误也需要经过最终鉴权：会话失效返回 `Unauthenticated`，资料版本冲突返回 `PreconditionFailed`，身份有效但旧密码错误返回 `Forbidden`。成功后不签发新令牌，需要重新登录。

## 注销普通账户

本人注销时验证自己的密码。管理员代办时验证管理员的密码，条件版本取自目标账户。密码验证在事务外执行，最终写入前重新检查操作者的会话、密码版本与目标资料。受理、会话撤销、分享失效和活动上传的取消标记一起提交。管理员随后可按原用户 ID 查询任务，即使原登录名已被其他人使用。

[注销调度端口](../ports/AccountDeletionDispatcher.h) 返回受理时的快照。[清理用例](AccountDeletionCleanup.cc) 每次推进一个持久阶段或批次；文件操作及停机排空由运行时负责。

管理员可以用 `ListDeletions` 翻查本实例的任务。AccountService 在同一个读快照中验证管理员会话、核对游标绑定、读取这一页。每一页都会重新鉴权。已完成条目保留原用户 ID 和任务状态，登录名为空。同名重新注册后，旧任务仍指向原 ID。

批量代办只验证一次管理员密码。每个目标的写事务仍会复核管理员会话、验密时的密码版本和目标自己的 ETag。一个目标的条件过时，其他成员仍可受理。批量禁用和撤邀也分别调用单项用例；再次撤销已撤销的邀请会成功，审计只记录首次变更。三个命令共用[管理批量调度端口](../ports/BatchDispatcher.h)。

## 接入与测试

命令与返回值见 [IdentityCommands](IdentityCommands.h) 和 [AccountCommands](AccountCommands.h)。HTTP 调用者通过 [IdentityDispatcher](../ports/IdentityDispatcher.h) 提交任务；排队、限流和完成回调由 [IdentityExecutor](../../runtime/IdentityExecutor.h) 实现。

[身份服务测试](../../../tests/integration/IdentityService_unittest.cc)与[账户服务测试](../../../tests/integration/AccountService_unittest.cc)使用真实 SQLite 和密码适配器，覆盖事务失败、权限、分页、条件冲突，以及密码计算期间发生的登录、登出、禁用和资料修改。
