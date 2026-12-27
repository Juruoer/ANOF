// 声明初始化参数以及新建和补完两种命令入口。

#pragma once
#include <anof/application/maintenance/TransferInitialization.h>

#include <array>
#include <string>

namespace anof::app {
/// 保留命令行输入的原始文本，转换前不创建实例。
struct InitArguments {
    std::string root, login, displayName;
    // private bytes/nodes, public bytes/nodes, contribution bytes/nodes，均无隐藏默认。
    std::array<std::string, 6> quotas;
    std::string maxUsers = "10";
    bool developmentHttp = false;
    std::optional<std::string> contentKeyFile{};
    std::string contentBudget;  // 必填，无默认预算。
    std::string diskSafetyMinimum = "1073741824";
    std::string diskSafetyPercent = "5";
};

/// 检查路径、额度和传输参数，失败时无需读取口令。
Result<TransferInitOptions> parseInitOptions(const InitArguments& arguments);

/// 验证参数后从终端取得密码并执行首次引导，返回进程退出码。
int initialize(const InitArguments& arguments);

/// 继续发布已有初始化，不重新收集管理员口令。
int finish(const std::filesystem::path& root);
}  // namespace anof::app
