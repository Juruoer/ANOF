// 封装离线命令参数与选定操作的执行入口。

#pragma once
#include <memory>
namespace CLI {
class App;
}
namespace anof::app {
/// 注册离线维护命令并保存解析结果，命令树须覆盖参数使用期。
class OfflineCommands {
public:
    /// 向传入的命令树注册参数，解析结束前不能销毁选项存储。
    explicit OfflineCommands(CLI::App&);
    ~OfflineCommands();

    /// 判断当前选择是否由离线入口处理。
    bool selected() const;

    /// 同步执行所选操作并按输出模式报告结果，返回进程退出码。
    int run(bool json);

private:
    struct State;
    std::unique_ptr<State> state_;
};
}  // namespace anof::app
