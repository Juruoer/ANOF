# 服务进程、HTTPS 与安装测试

这些测试在临时目录中运行真实服务进程。登录会话、安全记录与存储统计、账户注销、上传窗口、内容维护、分享和预览测试随测试配置注册。HTTPS 和安装测试按下文的构建选项启用。

## 明文和加密实例

[content_maintenance.py](content_maintenance.py) 分别创建明文和加密实例。`anof_content_maintenance_process_test` 检查上传、检查报告、修复、备份和新目录恢复。测试还会移走或替换临时密钥，核对失败时没有生成可执行计划或发布恢复目录。`anof_content_user_limit_process_test` 单独检查停机修改人数上限。

临时密钥放在当前用户主目录下的私有目录中。如果初始化失败，先检查主目录是否可写，以及上级目录是否符合[密钥路径要求](../../deploy/README.md#选择文件内容的存储方式)。

```sh
ctest --preset debug-tests -R '^anof_content_(maintenance|user_limit)_process_test$'
```

## 登录与会话

[会话测试](session_management.py)让两个连接竞争最后一个登录名额。随后重启服务，调低上限并缩短期限，检查旧登录仍能列全、到期时间不变，以及释放名额后新期限生效。开发 HTTP 的能力查询应报告 Cookie 登录关闭，HTTPS 代理测试检查开启后的行为。

```sh
ctest --preset debug-tests -R '^anof_session_management_process_test$'
```

## 安全记录和存储统计

`anof_activity_process_test` 运行 [activity.py](activity.py)。管理员和两名成员分别查询安全记录、管理操作和存储明细，核对权限及筛选结果。重复的密码错误在重启前发出，重启后再读记录，避免把异步写入的等待时间当成测试条件。

明文和加密实例都经过上传、目录复制、保存分享副本、移入回收站、还原和永久删除。测试把两棵树的文件引用与唯一内容对象对照，另行核算上传预留和加密开销。

## 注销与离线恢复

[账户注销进程测试](account_deletion.py) 在回环地址提交注销，留下待清理的上传，然后终止本次创建的服务进程。它分别恢复受理前和清理中的备份，核对旧身份、登录名复用、公共文件及回收站，再对原实例与恢复副本运行完整 FSCK。在受理前的恢复副本上，管理员还会禁用成员并批量代办注销。客户端丢弃回执正文，按原 ID 查到处理中任务后终止进程；重启后列表和单查应只找到同一条已完成记录。

```sh
ctest --preset debug-tests -R '^anof_account_deletion_process_test$'
```

## 上传容量和带宽

[上传窗口测试](upload_window.py) 通过回环 HTTP 触发四种登记上限，检查删除后两账户竞争最后一个名额、原键迟到、重启降额和已有任务的期限，再由两个账户共同传输数据，分别检查实例总限速与双层限速。

要复验大批量小文件，可从仓库根目录单独运行以下命令。脚本会在临时实例中每次登记最多 8 个文件，中途断开连接并重启，逐个核对 1001 个文件，再通过取消零字节任务把历史增加到 4097 条。输出包括启动耗时和数据库、WAL 的采样大小（字节）。这组较长的检查不随 CTest 自动运行。

```bash
python3 tests/deployment/upload_window.py cmake-build-release/apps/anof/anof --large
```

## HTTPS 代理

[tls_proxy.py](tls_proxy.py) 使用真实 ANOF 进程、nginx 和 Python 标准库 HTTPS 客户端。初始化在私有 PTY 内输入测试密码；所有实例、临时证书、代理配置、PID、日志和各类 nginx 临时目录都位于独立的 `/tmp/anof-tls-*` 目录。测试不安装系统服务、不写系统信任库，也不使用已有实例。

要运行这一组，先准备现成的 nginx 和 openssl 可执行文件。CMake 只有在显式设置 `ANOF_TEST_NGINX` 时注册 `anof_tls_proxy_integration_test`；没有该参数的测试总数不包含 TLS 验收。nginx 必须是已有可执行文件，CMake 不下载依赖；同时需要 Linux Python 3 和 openssl。沿用当前构建配置及数据库依赖，再设置：

```sh
cmake --preset debug-tests -DANOF_TEST_NGINX=/absolute/path/to/nginx
cmake --build cmake-build-debug --target anof --parallel 2
ctest --test-dir cmake-build-debug --output-on-failure -R '^anof_tls_proxy_integration_test$' -j 1
```

夹具分配回环临时端口，生成带 localhost SAN 的临时自签名证书，仅在测试客户端信任该证书。代理关闭默认请求头透传，白名单传递业务头，覆盖 Host/转发来源/HTTPS 标记。后台校验固定同源配置和可信代理，不以代理单层清洗替代应用检查。

[TLS 测试](tls_proxy.py)直接加载[代理模板](../../deploy/nginx/anof.conf)，用临时值替换端口、主机、证书和日志路径。它验证账户与分享 Cookie 能同时使用、密码挑战不会签发凭据、写入要通过同源检查。还会检查令牌模式隔离、伪造代理头、上传和保存副本，并扫描日志是否包含测试凭据。

明文和加密实例都通过代理核对 Cookie 与 Bearer 会话列表、撤销和退出。测试还核对代理覆盖的来源地址、客户端名称和平台与登录事件一致。UTF-16 预览和附件也经过代理。测试核对 HEAD、Range、条件响应、缓存和安全头，检查撤销后新读取失败而副本仍可用。明文轮次还会用[传输策略测试](transfer_policy.py)让两个凭据分别读取附件和预览，验证同一账户的带宽限制。普通请求有 5 秒期限和 512 KiB 响应上限，整个测试的 CTest 超时为 60 秒。

这组测试使用源码里的模板。下面的部署测试从安装目录读取同一份模板，两者共用配置替换逻辑。

## 安装与部署示例

启用安装并随附 SQLite 时，`anof_server_install_test` 会安装并移动整个 Runtime 目录，检查程序版本、SQLite 加载路径、初始化、就绪和停机解锁。它只需本机回环 HTTP。测试还会逐字节比对安装的 OpenAPI 文件和仓库版本，并检查程序是否拒绝旧格式和无效配置。

另外指定 nginx 后，`anof_install_deployment_test` 在明文和加密实例上检查 HTTPS 就绪、未配置路径返回 404、Cookie 登录、来源校验、上传、范围下载和日志脱敏。它会查询服务器能力和当前会话，核对初始化、部署示例与恢复目标的登录策略，并从管理员概况核对三层下载上限。停机后执行完整检查、备份和新目录恢复，再核对旧会话失效、匿名并发默认值和下载内容。

[安装测试](install_smoke.py)还核对目录复制、注册默认额度、恢复后的策略值和版本条件。邀请用例通过 HTTPS 创建和回看邀请码，检查批量删除的数量边界、重复 ID 和逐项结果。恢复后，旧码既不能回看也不能注册。测试会再创建一个邀请，重启服务后核对能否取回同一个新码。

```sh
cmake --preset debug-tests -DANOF_ENABLE_INSTALL=ON -DANOF_BUNDLE_SQLITE=ON -DANOF_TEST_NGINX=/absolute/path/to/nginx
cmake --build --preset debug-tests --target anof
ctest --preset debug-tests -R '^anof_(server_install|install_deployment|tls_proxy_integration)_test$'
```

测试使用私有临时目录和回环端口。测试结束后清理实例和子进程，系统服务和证书库不受影响。

## 分享与恢复

[分享访问测试](share_access.py)从实际配置启动服务，检查管理员概况和实时计数。它混合使用附件和预览，分别占满匿名、账户和实例名额，检查限速、撤销、节点移出范围及连接关闭后的名额回收。账户禁用、重新启用和注销也在真实进程中验证。

[双账户测试](shared_preview.py)分别使用明文和加密实例。匿名访客兑换凭据后登录，保存目录和单个文件，核对逐项结果、接收者用量和物理存储。撤销链接、清空原件、完整检查和重启后，副本仍能预览和下载。测试还用普通、匿名分享和登录分享三种方式读取 UTF-16、大 ID3、MP4 和 QuickTime 样本，逐字节对照附件。HTTP 请求可以模拟跳转和分段读取，不能证明浏览器会在何时发出下一段请求。

```sh
ctest --preset debug-tests -j1 -R '^anof_(share_access|shared_preview)_process_test$'
```

[安装测试](install_smoke.py) 在明文和加密模式下分别备份有效分享，重启源实例后重新兑换并撤销，再恢复先前备份。旧令牌和访问会话都不能打开恢复后的文件，新分享可以。

服务器会拒绝创建时间晚于当前 UTC 的分享。安装测试、双账户测试和 TLS 测试在兑换前检查时间。若发生回拨，最多等待 12 秒，防止把尚未生效造成的 404 误判为撤销成功。请求失败不会自动重发。
