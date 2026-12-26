# ANOF 命令行

`anof` 提供实例初始化、前台服务和停机维护命令。

## 构建与启动

从项目根目录按 [构建说明](../../BUILDING.md) 准备依赖并执行：

```sh
./scripts/build.sh --preset release
./cmake-build-release/apps/anof/anof --help
```

程序位于 `cmake-build-release/apps/anof/anof`。安装、创建实例与 HTTPS 部署见 [部署说明](../../deploy/README.md)。`init` 要求已有空的 0700 目录，密码在终端无回显输入；`serve` 不会自动创建实例。需要加密文件内容时，在首次 `init` 时指定 [`--content-key-file`](COMMANDS.md#创建实例与完成中断的初始化)，并将密钥与备份分开保管。

```sh
anof init --help
anof serve --root /absolute/path/to/instance
```

`anof` 表示本次构建或安装的程序。服务报告 `ANOF_READY` 后才可使用；停止发送 SIGINT 或 SIGTERM，等待清理完成。

## 本地维护与开发

配置检查、账户数量上限调整、管理员密码重置、FSCK、受限修复、停机备份及新目录恢复也由此程序提供。维护前停止服务并确认实例锁可取得；修复原始副本与产品备份不能混用。命令参数见 [本地运维](COMMANDS.md#本地运维)，部署流程见 [部署说明](../../deploy/README.md)。

要修改命令解析、输出或进程控制，可以继续阅读 [组件与测试](DESIGN.md)和 [runtime](../../anof/runtime/README.md)。
