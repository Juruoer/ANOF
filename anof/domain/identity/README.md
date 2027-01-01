# 身份领域值

身份领域值让入口和业务使用同一套账户、会话和秘密类型。例如，登录名在这里统一大小写，密码则原样保留；读取数据库或 HTTP 请求后，都需要先得到这些受检值。实际鉴权和密码计算由应用与适配器完成。

## 账户与文本规则

[IdentityValues.h](IdentityValues.h) 定义登录名、显示名、凭据模式、独立邀请摘要及受检数量。登录名为 3～32 个 ASCII 字节，首字符字母，其余可含数字、下划线、连字符；大写规范为小写，不裁剪空白。显示名为 1～128 个有效 UTF-8 字节，不含 NUL 或 C0/C1 控制字符。分页大小 1～200、用户上限和邀请使用上限 1～10000，密码版本至少为 1。

在册账户用 `UserProfile.enabled` 区分启用或禁用。注销受理后，原用户 ID 依次进入 `Deleting` 和 `Deleted`；公共节点和贡献账本始终引用这个 ID。同名重新注册的成员另有自己的 ID。

[AccountDeletion.h](AccountDeletion.h) 定义账户生命周期和清理进度。任务受阻时保留所在阶段和原因；完成后仍可按原 ID 查询。受理时检查账户资料版本，推进清理时检查任务自己的版本。

[DeletionListing.h](DeletionListing.h) 定义任务页的条目与翻页位置。列表按受理时间降序排列，同一时刻按原用户 ID 升序。即使任务从处理中变为受阻或完成，这两个定位字段也保持不变。条目中的登录名可为空，完成后固定为空。

## 密码和令牌的寿命

[Secrets.h](Secrets.h) 中密码、token、邀请码输入、编码哈希均不可复制，只可移动。秘密使用独立堆缓冲，移动移交分配，覆盖/析构清零自身缓冲；view 只供同步借用，不能在所属对象移动或销毁后保留。不保证清除调用者、解析器、寄存器或分页副本，不提供通用日志/JSON 序列化。

密码为 8～64 个 ASCII 字符，仅允许数字、大小写英文字母及 `.:@$!%*#_-~?&^`，不要求字符类别组合。不规范化或裁剪，空格、控制字符和其他字符均拒绝。Session token 为 32 字节数据的 43 字符规范无 padding base64url；邀请文本在其前加 `anof_invite_`。格式检查不证明随机性、摘要对应关系或凭据有效性。

`EncodedPasswordHash::parse` 检查最长 512 字节的 Argon2id v19 PHC 结构，显式接受 `PasswordHashLimits`。m/t/p 必须为正整数且不超过预算，m 至少为 8p；盐和哈希分别为 16～64 字节的规范无 padding base64。此检查不计算密码、不校准预算，也不保证所有 crypto 后端都支持该结构范围；实际适配器须按选定算法策略进一步约束。

## 会话、模型与事件

[User.h](User.h)、[Session.h](Session.h)、[Invite.h](Invite.h) 将公开用户属性与秘密密码快照分离。UserProfile 中 epoch 等内部字段不应直接全部序列化为 HTTP 用户表示。`UserListPosition` 仅保存用户 ID，供按规范 ID 升序的 seek 分页使用，不含游标编码或权限。[InviteHistoryRecord](InviteHistory.h) 将邀请信息、注册摘要与回看密文放在一起。撤销后仍有记录，删除后不再返回该记录。这些类型检查各自的字段。用户、会话和邀请之间是否匹配，仍由应用和仓储检查。

[Session.h](Session.h) 区分签发时交给调用者的令牌、写入仓储的摘要和列表展示的 `ActiveSession`。每条登录另有一个公开的 `SessionId`，供本人指定撤销目标。知道 ID 不能代替持有凭据。

[LoginOrigin.h](LoginOrigin.h) 把可信入口确定的地址和客户端提供的展示信息分开。地址取自登录请求，名称和平台可以各自缺省，后续请求不会更新它们。不能根据名称或平台合并会话。

[Activity.h](Activity.h) 定义事件类型与可见范围。个人和管理员查指定账户时都得到 `SecurityEvent`，管理操作使用独立的 `AdminAuditEvent`。同一时刻的记录还要按来源和来源内序号区分。`ActivityPosition` 保存这三个排序值，`ActivityBinding` 则限定谁能在哪次查询中使用这个位置。

[SessionSettings](SessionSettings.h) 限制新登录的期限和名额。期限按签发时刻加整天计算，超出时间类型范围时拒绝签发。列表的硬上限为 128，独立于当前配置的签发上限，避免重启降额后漏掉仍然有效的登录。

[IdentityEvent.h](IdentityEvent.h) 使用 variant 要求事件对应的归属字段，不接受任意 action 或秘密载荷。领域值不负责事件持久化。

## 网站地址

[PublicOrigin.h](PublicOrigin.h) 解析有界 HTTPS Origin，规范 DNS 大小写、IPv6 和默认 443 端口；拒绝路径、userinfo、查询/片段和歧义数字主机。配置校验要求保存规范值；请求可在解析后比较规范值。 可信代理值仅接受精确 `127.0.0.1` / `::1`，不支持 CIDR。这些值校验不执行 HTTP 头或 CSRF 检查。

## 测试

[IdentityValues_unittest.cc](tests/IdentityValues_unittest.cc) 覆盖大小写、UTF-8/NUL/控制字符、字节边界、秘密移动、规范 base64 尾位、PHC 参数预算及整数溢出。所有测试使用内存小样本，不执行密码哈希或资源压力测试。
