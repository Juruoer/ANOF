// 定义创建目录的流回调工厂与独立的业务终态观测。

#pragma once

#include <anof/application/ports/CreateDirectoryDispatcher.h>
#include <anof/transport/http/HttpApi.h>

namespace anof::http {

/// 任务完成时的诊断快照，exchangeActive 仅说明当时 HTTP 状态尚在且未取消。
struct DirectoryTaskRecord {
    RequestId requestId;
    std::uint64_t taskId;
    std::optional<CreateDirectoryAttempt> attempt;
    bool cancelledBeforeStart;
    std::optional<ErrorCode> error;
    bool exchangeActive;
};
/// 在所属循环接收业务结果，可能晚于连接关闭，回调不得阻塞。
using DirectoryTaskObserver = std::function<void(DirectoryTaskRecord)>;

/// 为创建目录路由生成流式处理器。每次交换单独收体，检查就绪后才向调度器提交命令。
/// 任务完成时即使连接已关闭也可以通知观察者，只有仍活跃的交换才发送结果。
class CreateDirectoryHandler {
public:
    /// 绑定目录调度器和可选的任务观察者。缺少就绪回调时抛出 invalid_argument。
    /// 调度器及回调依赖须覆盖全部已接纳任务的完成通知，观察者须在所属循环内有界、非阻塞地执行。
    CreateDirectoryHandler(CreateDirectoryDispatcher& dispatcher, std::function<bool()> ready,
                           DirectoryTaskObserver observer = {});
    /// 生成供 HttpApi 使用的目录请求回调。回调复制配置并借用调度器，可在处理器对象销毁后使用。
    CreateDirectoryStream stream() const;

private:
    CreateDirectoryDispatcher* dispatcher_;
    std::function<bool()> ready_;
    DirectoryTaskObserver observer_;
};

}  // namespace anof::http
