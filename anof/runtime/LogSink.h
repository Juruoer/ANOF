// 限定可记录的事件、字段和日志队列统计。

#pragma once
#include <anof/core/Id.h>

#include <chrono>
#include <memory>
#include <optional>
#include <string_view>
namespace anof::runtime {
/// 限定可写入日志的业务事件种类，避免透传第三方原始文本。
enum class LogEvent { Access,
                      Ready,
                      Stopping,
                      Stopped,
                      Failure,
                      Library,
                      Dropped,
                      AuditRetention };

/// 决定记录的严重程度及输出选择。
enum class LogLevel { Info,
                      Warning,
                      Error };

/// 保存一次请求的结构化日志字段，供日志线程异步输出。
/// route/code/outcome只能来自静态映射，禁止原请求、头、路径、正文和异常字符串。
struct LogRecord {
    LogEvent event = LogEvent::Failure;
    LogLevel level = LogLevel::Info;
    std::optional<RequestId> requestId;
    std::optional<OperationId> operationId;
    std::string_view route = "unmatched", code = "OK", outcome = "confirmed", stage = "runtime";
    unsigned status = 0, port = 0;
    std::uint64_t durationUs = 0, responseBytesSubmitted = 0;
};

/// 区分接纳、丢弃、写入及输出失败的累计次数。
struct LogSnapshot {
    std::uint64_t accepted, dropped, written, writeFailures;
};

/// 将生产者提交的日志交给独立线程输出，用有界队列隔离业务执行和日志写入。
/// 生产者须在停止前退出。可通过统计快照区分排队时丢弃和实际输出失败。
class LogSink {
public:
    /// 借用输出和诊断描述符，临时切换为非阻塞，析构时恢复原标志。
    explicit LogSink(int output = 1, int errors = 2);
    ~LogSink();

    /// 检查字段并尝试入队，成功不保证底层已经写出。
    bool tryEmit(const LogRecord&) noexcept;

    /// 最多用两秒刷新积压输出，随后仍须等待消费者线程实际退出。
    void stop();

    /// 读取当前累计统计，不等待队列写空。
    LogSnapshot snapshot() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}  // namespace anof::runtime
