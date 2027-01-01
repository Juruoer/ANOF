# 启动、时钟与等待诊断

排查启动变慢时，可用[恢复探针](#启动对账和进程就绪时间)区分元数据访问和进程启动的开销。如果测试偶发超时，或关停迟迟不能完成，可以用这里的工具同时观察时钟和进程阶段。工具只记录信息，不修改系统时间或测试期限。

- `observe_clocks.py`：使用 Python 标准库，每 20ms 采样系统时间与单调时钟，串行运行四组 HTTP 测试、 ServeProcess 测试和独立定时器探针。每轮六个进程；默认三轮，最多十轮。单进程上限为 45 秒，探针为 15 秒，超时会终止该次进程组。输出目录必须尚不存在，避免覆盖已有证据。
- `WaitTrace.h`：设置 `ANOF_WAIT_TRACE` 时输出等待调用位置、回调顺序、单调经过时间、系统经过时间和 最近一次完成条件检查结果。不会为诊断额外执行有副作用的 predicate；`observed_done=0` 仅表示最近的检查未完成，不代表超时回调执行瞬间重新检查过。调用点由 GCC/Clang 的 C++17 内建函数捕获。
- `TimerProbe.cc`：只依赖 muduox EventLoop，运行 1ms 周期任务和三秒截止任务，报告实际经过时间、 时钟偏移变化和最长周期回调间隔。该目标默认不构建、不注册为 CTest；返回零仅表示探针运行完成。

## 采样时钟与测试进程

先从项目根目录构建所需目标，再运行采样：

```sh
cmake --build cmake-build-debug --parallel 2 --target anof_timer_probe \
  anof_http_identity_handlers_unittest anof_http_identity_stream_unittest \
  anof_http_account_writes_unittest anof_http_create_directory_unittest \
  anof_serve_process_integration_unittest
python3 tests/diagnostics/observe_clocks.py --build cmake-build-debug \
  --output cmake-build-debug/clock-observation --rounds 3
```

`timeline.jsonl` 保存原始纳秒采样和进程开始/结束标记，各进程日志保留 Boost 用例边界和诊断输出。 C++ 输出的 `mono` 与 Python 的 `mono_ns / 1e9` 可在本项目 Linux 平台上对齐。以单调时间排序，比较 `offset_change_ns` 和失败时间；探针的 `elapsed` 应与三秒目标比较，不能只看退出码。

此工具用于短时环境排查，不是压力测试或性能基准。采样线程也可能被调度延迟，因此跳变时刻只定位到相邻采样之间；一次通过不能证明环境稳定。探针应通过 runner 运行，以保留独立的进程超时保护。

## 查看服务停止过程

使用 `--serve-only` 可只运行 ServeProcess；runner 同时设置 `ANOF_SHUTDOWN_TRACE`，启用 runtime/serve 的阶段记录。直接运行程序时，默认不输出这些记录。`SHUTDOWN_TRACE` 包含 pid、单调/系统时间和事件：

- `serve`：消费停止信号、停止回调请求退出 loop、loop 返回、开始销毁实例。
- `identity` / `metadata`：请求停止、worker 最后通知/准备返回、退出 future 未就绪/就绪、join 后停止。 `worker_returning` 仅表示即将返回，真正退出以 `exit_future_ready` 和 `stopped` 为准。
- `http`：开始 stop 和完整 stop 回调完成，不将响应结束当作连接已清理。
- `instance/barriers`：`a` 是 runtime 停止、`b` 是 identity 停止、`c` 是 HTTP 停止；runtime 本身也依赖 HTTP，因此 metadata 是否已退出应结合 metadata 的 `stopped` 事件判断。
- `pump`：对象/状态对象的绑定记录，以及超过 100ms 的恢复轮询间隔（`a` 为毫秒数）。相邻的 `bind_state` / `state` 启动记录对应同一个 pump；executor 的 object 是该 pump 地址。

ServeProcess 会记录父进程四秒退出等待的起止，并在诊断模式输出捕获的子进程日志。失败时额外读取 `/proc/<pid>` 的 timerfd、仍持有的 IPv4 TCP socket 和线程等待位置；此快照在原期限失败后获取，不延长测试期限。TCP 行保留 Linux `/proc/net/tcp` 格式（第四列是状态，`05` 为 FIN_WAIT2）。 快照可能与进程并发变化，缺失行不是资源已清理的充分证据；不读取数据库、配置或凭据。

```sh
python3 tests/diagnostics/observe_clocks.py --serve-only --build cmake-build-debug \
  --output cmake-build-debug/shutdown-observation --rounds 3
```

诊断输出会影响线程调度，尤其最后通知与真正退出之间的窗口；观察到的先后关系只说明该次运行。 关停策略、线程 join 条件、grace 和父进程超时均未因诊断改变。

## 业务 UTC 与上传失败诊断

设置 `ANOF_TRANSFER_DIAGNOSTICS=1` 后，上传应用在进度有效期计算、仓储替换或事务提交失败时，向 stderr 输出 `ANOF_TRANSFER_DIAGNOSTIC`。默认关闭，不改变时钟返回值、事务结果、重试或期限。 字段包括规范 upload_id、stage、错误分类及枚举数值、创建/前后进度/终态 UTC 微秒、generation 和 offset； terminal_us=-1 表示无终态时间。不输出凭据、名称、请求正文或 SQL 文本；诊断仍会影响执行时序。 `progress.expiry`与`save.replace`失败不能等同于 SQLite COMMIT 失败，真正提交阶段标为`save.commit`。 数值错误码仅用于当前源码定位，不是稳定 wire 协议。

HTTP 集成测试失败会显示 method、无 query 的 path、期望状态和响应；下载夹具的 PATCH 另显示 offset/length。 上传子进程夹具失败打印错误枚举及 UTC 前后值、steady 经过时间，父进程区分提前退出与计划 SIGKILL。 本地命令进程失败只输出命令类别、stdout/stderr 长度和白名单错误字段，不回显参数值、PTY、原始 message 或凭据。 服务子进程退出时最多转录 16 条固定格式上传诊断，避免其 stderr 随夹具销毁丢失。

要收集一次上传相关诊断，可以执行：

```sh
ANOF_TRANSFER_DIAGNOSTICS=1 BOOST_TEST_LOG_LEVEL=test_suite \
ctest --test-dir cmake-build-debug -V --output-on-failure -j 1 \
  -R '^(anof_account_service_integration_unittest|anof_upload_executor_integration_unittest|anof_http_upload_integration_unittest|anof_http_download_integration_unittest|anof_client_protocol_test|anof_client_process_integration_unittest|anof_transfer_client_process_unittest)$'
```

[账户及上传应用测试](../integration/AccountService_unittest.cc) 的 `clock_rollback_*` 用例注入可控业务时钟，核对上传回拨下进度、终态及保留量，以及账户更新时间与提交响应的一致性。[HTTP 身份集成测试](../integration/HttpIdentity_unittest.cc) 覆盖时钟回拨和重启后的真实响应、时间戳与 ETag。 真实系统时钟的 UploadExecutor 用例没有注入回拨。日志中的 CommitOutcomeUnknown 也可能来自原有故障注入，必须结合用例边界和 stage 判断，不能仅凭某一条诊断认定环境故障。以上命令不修改宿主/WSL 时间。

## 启动对账和进程就绪时间

[恢复探针](RecoveryProbe.cc)在独立临时库中准备账户、目录、上传、回收树或审计记录，然后调用服务启动时使用的 `auditTransferMetadata`。它不会打开现有实例。需要 GNU C++、配套的 gcov 和 Python 3。在仓库根目录执行以下命令，输出目录须尚不存在。

```bash
cmake --preset release-tests
cmake --build --preset release-tests --parallel 2 --target anof_recovery_probe anof_recovery_counts
python3 tests/diagnostics/observe_recovery.py --build cmake-build-release --smoke --output cmake-build-release/recovery-smoke
```

`--smoke` 每个维度只检查最小样本。去掉它并另选输出目录，可测至一万条目录或历史记录，耗时随机器和文件系统变化。两个探针都按需构建，不参加常规 CTest。

- `database.csv` 按微秒分别记录准备、打开连接、对账与关闭。每组只准备一次，setup_us 在同组各行重复。前两次用于预热。verify_us 在单独的 verification.csv 中，验密不访问数据库。
- `visits.csv` 来自单独编译的 gcov 进程，记录应用层调用和循环体执行次数。更改对账算法后，先检查[采样脚本](observe_recovery.py)中的 SITES 是否仍准确。计时程序不使用覆盖率插桩。
- `summary.csv` 给出中位数、最大值和 20 次样本的 p95。它不包含创建测试数据的时间。

如需测量从启动服务到就绪的时间，可在允许监听回环地址的环境运行下面的命令。测试会在当前用户主目录下创建私有临时实例，并用同一份已停机数据分别启动明文和加密样本。每种模式都测空实例和带已发布文件、未完成上传的实例。

```bash
cmake --build --preset release-tests --parallel 2 --target anof
python3 tests/diagnostics/observe_recovery.py --server cmake-build-release/apps/anof/anof --output cmake-build-release/recovery-process
```

initialization.csv 记录初始化。process.csv 中每组第 0 次单列，第 1、2 次预热，之后五次计入就绪时间汇总。login_us 包含完整的登录请求，不能当成纯验密时间。测试不会清空操作系统缓存。
