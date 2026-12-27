// 约定创建目录任务的接纳、拒绝与完成通知。

#pragma once

#include <anof/application/drive/CreateDirectory.h>
#include <anof/application/ports/TaskDispatcher.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <variant>

namespace anof {

/// 将创建任务的完成状态与提交时的任务对应。
struct CreateDirectoryCompletion {
    std::uint64_t taskId;
    std::variant<Result<CreateDirectoryResult>, CancelledBeforeStart> outcome;
    std::optional<CreateDirectoryAttempt> attempt;
};

/// 消费一次目录创建结果，不能依赖请求对象仍然存活。
using CreateDirectoryCallback = std::function<void(CreateDirectoryCompletion)>;

/// 把创建目录的阻塞工作移交给有界执行器。
class CreateDirectoryDispatcher {
public:
    virtual ~CreateDirectoryDispatcher() = default;

    /// 向元数据执行器提交创建目录的请求。
    /// 仅所属 loop 调用。Accepted 保证一次延后的 loop 完成回调（包括取消）；拒绝不再回调。
    /// context/command 必须自有；callback 只弱引用 HTTP 状态，不捕获 borrowed 视图或 writer。
    /// 命令及闭包须有界；当前 HTTP 调用方先执行 64 KiB 正文与 DTO 校验。
    virtual TaskSubmission trySubmit(RequestContext context, CreateDirectoryCommand command,
                                     CreateDirectoryCallback completion) = 0;
};

}  // namespace anof
