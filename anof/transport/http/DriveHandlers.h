// 为节点变更和永久删除选择文件管理命令。

#pragma once
#include <anof/application/ports/DriveDispatcher.h>
#include <muduox/net/http/HttpRequestDecision.h>
namespace anof::http {
/// 为节点移动、改名、复制、移入回收站和永久删除选择处理方式，未匹配时返回空选项。
/// 选择时借用请求和路径，异步回调保留自有命令和条件。调度器须活过任务完成。
std::optional<muduox::net::HttpRequestDecision> driveDecision(
    const muduox::net::HttpRequest&, std::string_view pattern, std::optional<std::string_view> routeId,
    RequestContext, DriveDispatcher&, const std::function<bool()>& ready);
}  // namespace anof::http
