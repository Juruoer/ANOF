// 定义初始化标记编解码、阶段错误及发布时使用的系统调用。

#pragma once

#include <anof/application/ports/InstanceInitialization.h>
#include <sys/types.h>

#include <string_view>

namespace anof::infrastructure::system::detail {
/// 严格读取待完成标记，同时返回操作与实例身份。
InitResult<InitializationIdentity> parsePending(std::string_view, InitStage);
/// 解析已发布标记，可选输出内容绑定。
InitResult<InstanceId> parseFormat(std::string_view, InitStage, ContentBinding* content = nullptr);
/// 编码可供续作核对的初始化身份与目标版本。
std::string pendingText(const InitializationIdentity&);
/// 生成正式实例标记，省略只在创建期间使用的操作身份。
std::string formatText(const InitializationIdentity&);
/// 将适配器错误映射到当前初始化阶段。
InitFailure initializationError(ErrorCode, InitStage);
/// 按系统调用失败时保存的错误号分类。
InitFailure initializationErrno(int, InitStage);

/// 初始化文件写入、同步、无覆盖发布和删除所用的系统调用表。
/// 每个初始化器持有独立副本，测试替换其中的操作不影响生产工厂。
struct InitializationFileOps {
    ssize_t (*write)(int, const void*, std::size_t);
    int (*sync)(int);
    int (*renameNoReplace)(int, const char*, int, const char*);
    int (*unlink)(int, const char*, int);
};
/// 取得不覆盖发布所需的真实系统调用。
InitializationFileOps initializationFileOps();
/// 校验并复制调用表，供单个初始化器使用。
InitResult<std::unique_ptr<InstanceInitializer>> makeLinuxInstanceInitializerWith(InitializationFileOps);
}  // namespace anof::infrastructure::system::detail
