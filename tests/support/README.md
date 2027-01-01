# 共享测试夹具与契约

[ContentFixture.h](ContentFixture.h) 和 [Content_unittest.cc](Content_unittest.cc) 用于构造和检查内容描述、检查点与计量结果。管理员资源请求的调度夹具见 [AdminResourceDispatcherFixture.h](AdminResourceDispatcherFixture.h)，默认额度和实例限制的约束见 [AdminResource_unittest.cc](AdminResource_unittest.cc)。

[SharingFixture.h](SharingFixture.h) 提供可重建的 ID 和可回拨的时钟。[ShareDispatcherFixture.h](ShareDispatcherFixture.h) 允许测试控制任务接纳、取消和完成顺序。核对分享者名称脱敏、兑换结果、批次大小和预览前缀长度时，见[共享契约测试](Sharing_unittest.cc)。需要真实事务的场景见[访客集成测试](../integration/Visitor_unittest.cc)。

[ActivityFixture.h](ActivityFixture.h) 提供可控时钟、不同账户和登录来源。测试可以分别接管安全记录、管理审计和存储统计的提交，模拟拒绝或迟到的完成通知。核对真实数据库的排序、清理和事务时，使用[仓储契约](../persistence_contract/ActivityContract_unittest.cc)。

[SessionManagementFixture.h](SessionManagementFixture.h) 允许测试分别控制列表、单撤和退出其他登录的完成结果。[PreviewInputFixture.h](PreviewInputFixture.h) 构造媒体结构并控制定位读取和计时。[共享测试](SessionPreview_unittest.cc)核对会话期限、Cookie 剩余秒数、命令归属、块对齐和探测预算。

## 事件循环等待

异步测试需要让事件循环继续运行，直到条件满足或等待超时。[EventLoopWait.h](EventLoopWait.h) 为此提供 `anof::test::waitFor(loop, predicate, seconds, file, line)`。 它只能在所属 loop 线程、loop 未运行时调用，不支持嵌套事件循环。默认轮询间隔为 1ms，等待上限为 3s；调用方仍应配置有限 CTest 超时，因为 loop 内的阻塞回调无法由定时器抢占。

## 完成与超时的先后顺序

`predicate` 是检查结果是否已经到达的函数。进入等待时先调用一次，之后定期检查。谁先被观察到，就以谁为准：

- 轮询先观察到完成，之后同批次的超时回调不能覆盖成功。
- 超时先发生，之后的轮询不会再调用 predicate，也不能将结果改为成功。
- 其他代码退出 loop 而尚未观察到完成时返回 false。
- predicate 抛异常时，在退出 loop 并清理定时器后向调用方重新抛出。

这是回调观察顺序，不保证真实完成时刻严格早于某个物理截止。返回、诊断和超时回调均不重新执行 predicate，因此 predicate 可以包含读取 socket 等副作用。初次已完成时直接返回；其他路径使用 RAII 取消本次定时器，共享状态的终态检查防止迟到回调再次访问 predicate。调用者仍须保证其他业务回调和 loop 的寿命。

## 定位等待失败

设置 `ANOF_WAIT_TRACE` 时记录双时钟诊断，格式见 [WaitTrace](../diagnostics/WaitTrace.h)。包装函数应转发默认 `__builtin_FILE()`、`__builtin_LINE()` 参数，以保留真正等待调用点的位置，不要在外层重复执行谓词或记录同一组事件。

## 控制批量操作

测试 HTTP 入口时，[BatchDispatcherFixture](BatchDispatcherFixture.h) 可以同时作为管理和文件调度端口传入。为正在测试的命令设置处理函数，即可检查收到的目标、保留回调，或返回提交拒绝。这样可以先让 HTTP 请求断开，再交回已接纳任务的结果，观察交换怎样结束。

测试目标之间的停止条件时，[BatchExecutionFixture](BatchExecutionFixture.h) 用预设回调表示一次次提交。用例可以推进单调时钟、注入结果，并从 `started` 检查实际开始了几个目标。用法见[批量契约测试](BatchContract_unittest.cc)。

## 等待辅助的回归测试

[回归测试](EventLoopWait_unittest.cc) 使用两个不同的过去单调期限，让真实 TimerQueue 在同一批次收集回调，分别验证完成先发生和超时先发生。另覆盖有副作用的谓词、初始完成、普通超时、外部 quit、异常清理以及再次驱动 loop 时没有旧谓词调用。测试不修改系统时钟，不依赖 sleep 或随机调时。

```sh
cmake --build cmake-build-debug --target anof_event_loop_wait_unittest --parallel 2
ctest --test-dir cmake-build-debug --output-on-failure -R '^anof_event_loop_wait_unittest$' -j 1
```
