# 密码学适配契约

本页供调用或修改 crypto 实现时查阅。业务中的典型调用顺序见 [README](README.md)；这里重点说明哪些输入可接纳、秘密归谁持有，以及失败是否能被解释为正常拒绝。

## 从密码输入到持久化编码

[SodiumPasswordPolicy](SodiumPasswordPolicy.h) 没有有效的默认工作策略。工厂先校验策略，再初始化 libsodium；无效参数返回 `InvalidArgument`，可报告的初始化或分配失败返回 `InternalError`。

| 参数 | 范围和关系 |
|---|---|
| `hashing.memoryKiB`、`verification.maxMemoryKiB` | 8～262144 KiB；转换为字节前检查 size_t 与 libsodium 限制 |
| `hashing.iterations`、`verification.maxIterations` | 1～10 次 |
| `hashing.parallelism`、`verification.maxParallelism` | 固定为 1 |
| 生成参数与接纳上限 | hashing 不得超过 verification |

这些是单次操作的接纳范围，不是进程 RSS 硬上限，也不是推荐密码强度。线程数、排队与内存总预算由装配层控制；适配器不校准参数。SQLite 的 `passwordHashLimits` 应与 verification 一致，否则数据库能读出的编码可能无法验证，或有效编码被读取层拒绝。

[hash](SodiumPasswordHasher.cc) 接受领域对象持有的 8～64 字节密码（ASCII 允许字符由共享 PasswordInput 校验），不 trim、归一化或截断。它生成 Argon2id v19 的 PHC 编码，使用独立随机盐，固定 16 字节盐和 32 字节输出，再复验生成的编码和参数，返回 move-only `EncodedPasswordHash`。已经移走秘密的空对象不作为有效输入。

`verify` 在计算前重新检查 PHC 结构、参数和固定盐/摘要长度，不因为编码曾在更宽预算下构造就直接接受。超预算、畸形或此适配器不支持的编码返回 `InvalidArgument`。计算完成后使用 `sodium_memcmp` 比较摘要：不匹配返回 false，算法失败返回 `InternalError`。实现没有把二者合并成“密码错误”。

调用者在计算前结束数据库快照或事务；验证后的账户 revision、epoch、启用状态仍要在最终写事务中复核。dummy hash 的选择、Session 签发和登录响应属于上层，不属于 PasswordHasher。

## 凭据的签发和摘要

[CredentialIssuer](SodiumCredentialIssuer.cc) 的 `issueSession`、`issueInvite` 每次取得 32 个新鲜随机字节，返回自有 `SecretToken` 和强类型摘要。Session 明文是恰好 43 字符的无 padding base64url；邀请增加 `anof_invite_` 前缀，总长 55。摘要均是原始随机字节的 SHA-256，编码文本和邀请前缀不参与哈希。

登录列表中的 `SessionId` 由 [SQLite 会话仓储](../persistence/sqlite/CONTRACTS.md#登录会话的查询与撤销)在登记时单独生成。它与令牌和摘要相互独立，只用于标识登录，不能用于认证。列表不返回令牌或摘要。

SessionDigest 与 InviteDigest 是不同类型。相同原始字节的数学摘要可能相同，类型隔离不依赖另一段哈希前缀。适配器不持久化、不定义到期或撤销；应用只有在关联事务确认提交后才能交付明文，提交未知不能当作签发成功。

[SessionTokenCodec](SodiumSessionTokenCodec.cc) 的 `digestBearer` 接收不含 HTTP scheme 的文本视图，仅接受 43 字符规范 base64url：字母表 `A-Z a-z 0-9 - _`，最后字符的低两位必须为零。空白、NUL、padding、额外数据或摘要文本均拒绝；输入不要求 NUL 结尾。

校验后解码器必须消费完整输入并得到恰好 32 字节，再计算 SHA-256。非法文本返回 `Unauthenticated`，已通过规范校验后的解码后置条件异常或哈希失败返回 `InternalError`。每次调用不初始化库、不访问随机源/文件/数据库，也不运行密码算法或进行正常路径堆分配。退出时清理局部解码缓冲区，不保留借用视图。

[InviteTokenCodec](SodiumInviteTokenCodec.cc) 复验自有 InviteTokenText 的长度、前缀及同样的规范编码。非法或已移走的输入为 `InvalidArgument`，内部哈希失败为 `InternalError`。它复用固定长度的解码逻辑，但不把带前缀邀请当作 Session 凭据。

## 邀请码的认证加密

[LinuxInviteKeyStore](../system/LinuxInviteKeyStore.h) 在持锁时读取实例密钥，返回绑定实例 ID 的 [InviteProtection](SodiumInviteProtection.cc)。装配者要核对数据库中的密钥标识，等最后一个借用任务退出后销毁对象，再释放实例锁。密钥标识是 ASCII 串 `ANOF:invite-key:v1:`、规范实例 UUID 与 32 字节密钥依次拼接的 SHA-256。

`seal` 和 `open` 在数据库事务外运行。两者都复核 55 字节规范邀请码和注册摘要，摘要按恒定时间比较。XChaCha20-Poly1305-IETF 的附加认证数据按顺序拼接 `ANOF:invite:v1:`、实例 UUID、邀请 UUID 和 32 字节原始摘要。UUID 使用小写带连字符形式，文本不含末尾 NUL。每次加密独立生成 nonce。96 字节载荷依次为版本 1、24 字节 nonce、55 字节密文和 16 字节认证标签。

解密认证或摘要复核失败返回 `IntegrityError`。成功时由调用方接管可移动的 `SecretToken`，适配器清零临时明文。持有密钥和数据库的人仍有能力恢复尚未删除的邀请码。

## 分享凭据

[ShareProtection](SodiumShareProtection.cc) 使用[实例分享密钥](../system/LinuxShareKeyStore.cc)。密钥标识由 `crypto_generichash` 以该密钥对 `ANOF:share-key:v1:` 和实例 UUID 的拼接计算。分享长凭据和短期访问凭据各取 32 个独立随机字节，编码为无填充 base64url。摘要使用 SHA-256，输入为单字节用途标记和规范编码文本，长凭据用 1，访问凭据用 2。

`issue` 生成分享 ID 和长凭据，用 XChaCha20-Poly1305-IETF 加密长凭据。载荷由版本 1、随机 nonce、密文和认证标签组成。附加认证数据依次拼接 `ANOF:share:v1:`、实例 UUID、分享 UUID、密钥标识和长凭据摘要。`reveal` 校验载荷、认证标签、凭据格式和摘要。更换密钥或把密文移至另一条分享都会使验证失败。

分享密码在事务外哈希和验证。[分享仓储](../persistence/sqlite/CONTRACTS.md#分享范围与生命周期)保存可选密码哈希，回看只能取回长凭据。凭据明文和密码不得进入日志或审计。

## 内容密钥与身份

[makeSodiumContentKeyStore](SodiumContentKeyStore.cc) 的 `load` 接收内容配置、禁入根目录列表和可选的预期绑定。新建实例可以省略预期绑定。明文模式同样返回非空 `ContentProtection`，其绑定不带密钥标识。已有加密实例必须匹配原标识，校验失败时不能退回明文。

外部主密钥是恰好 32 字节的二进制随机值，不接受全零，也不解码十六进制或 Base64。密钥文件须由服务账户持有，单链接，权限 0400 或 0600。逐级打开目录时禁止跟随符号链接，祖先只允许 root 或服务账户持有，组及其他用户不能写入。密钥路径没有共享临时目录例外，不能放在实例、维护工作目录或本次备份、恢复目标内。读取后重开核对设备号、inode、长度和 ctime。

`key_id` 是 ASCII 串 `ANOF-CONTENT-KEY-V1`（无末尾 NUL）与原始密钥依次拼接的 SHA-256。核对预期摘要使用恒定时间比较。数据库和标记仅保存绑定，配置记录路径。密钥缓冲区由[保护对象](internal/ContentProtection.h)持有并在销毁时清零。备份不含主密钥，丢失后不能凭标识恢复内容。

[makeSodiumContentIdGenerator](SodiumContentKeyStore.h) 为每次新登记生成独立 `ContentId`。发布只改变上传与 Blob 的归属关系，目录复制共享已有 Blob，均保留原内容身份。[真实实例测试](../persistence/sqlite/tests/SqliteContent_unittest.cc)覆盖明文和加密、错钥、重启及备份恢复。

## 请求 ID 与随机实体 ID

[RequestIdentity](SodiumRequestIdentity.cc) 在构造时取得 32 字节随机启动种子，只在对象内保存并在析构时清零。生产工厂不接受固定种子，不持久化或记录种子。实例复用同一个 provider，不按请求重新创建。

`forExchange(connection, request)` 对以下 66 字节作 SHA-256：

| 字节偏移 | 内容 |
|---|---|
| 0～17 | ASCII `ANOF/request-id/v1`，不含 NUL |
| 18～49 | 32 字节启动种子 |
| 50～57 | connection，8 字节大端 |
| 58～65 | request，8 字节大端 |

取摘要前 16 字节，保持其中原有 version/variant 位，按小写 UUID 分组生成 RequestId。仅当前 16 字节全零时，将最后一字节置为 1。编号 0 和 UINT64_MAX 都有效；相同 provider 和编号对得到相同结果。调用只读种子，使用固定栈缓冲，不维护编号映射；可以并发只读调用，但不能与对象销毁并发。

该接口没有 Result 通道：哈希失败抛 `std::runtime_error`，格式化不变量失败抛 `std::logic_error`，消息不含种子或输入。调用者必须处理异常，不能降级为正常外观的 ID。派生缓冲中的种子副本由 RAII 清零。请求 ID 仅用于关联，不保证跨启动绝对无碰撞。

实体 ID 使用不同的生成方式。Node、User、Space、Invite、Share、Instance、Operation、Upload、Blob、Trash，以及维护 Run/Plan/Action/Quarantine/Backup 每次都从新鲜的 16 字节安全随机值生成 UUID v4：第 6 字节高四位设为 `0100`，第 8 字节高两位设为 `10`，其余 122 位保持随机输入。布局保证非 nil，输出为小写 `8-4-4-4-12` 分组。实现见[共享 UUID 格式化](internal/RandomUuid.h)。

生成器不查询数据库、不处理唯一冲突，也不复用 RequestIdentity 的种子或计数器。唯一性冲突由持久化约束发现后，交给上层决定处理方式。[SodiumMaintenanceDigest](SodiumMaintenanceDigest.h) 则仅对传入的受限计划编码计算 SHA-256，不生成 ID、不读写文件或保留输入。

## 初始化与秘密清理

所有需要 libsodium 的工厂先调用共享初始化。初始化可能等待随机源，没有截止时间保证；库级致命终止不能转成 Result 或通过 C++ 异常恢复，不退回固定种子或较弱随机源。不要把这条初始化路径放到每次请求的摘要计算中。

适配器不记录密码、编码、token 或摘要。自有盐、原始 token、PHC 输出及计算临时缓冲由 RAII 清理；返回秘密由领域 move-only 对象持有并在析构清零。调用方输入、寄存器、分页及第三方库内部副本不在这一保证内，也没有 mlock 保证。

内部故障接缝用来验证初始化、计算、编码和异常分类，不替换生产全局 RNG，也不是公开的认证替代入口。相关回归导航见 [README](README.md#修改时检查什么)。

## 列表游标认证

[makeSodiumCursorAuthenticator](SodiumCursorAuthenticator.h) 每次构造生成独立的 32 字节随机密钥，返回 CursorAuthenticator。工厂初始化 libsodium，初始化或分配失败返回 InternalError。调用者将一个对象供同一服务实例的各列表使用，并持有到所有调用和回调退出；密钥不进入配置、数据库、备份或日志。

签名是 HMAC-SHA256，消息依次为共享 kCursorAuthenticationDomain（包含末尾 NUL）和原始 payload 字节。payload 长度必须为 1～1472 字节，空值或超限返回 InvalidArgument。适配器不解释 JSON，不做 Base64URL 编解码，不保存输入借用。签验同步完成，没有密码哈希、磁盘或网络工作。

verify 使用常量时间比较，标签不匹配返回 false，计算失败返回 InternalError。对象析构清零密钥，局部 HMAC 状态也在退出时清零。独立工厂、重启后的对象不能验证此前游标。有效标签只证明字节未被改动，应用仍需在当前授权快照内核对实例、用户、查询和排序绑定。
